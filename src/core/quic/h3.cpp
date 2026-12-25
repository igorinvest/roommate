#include "conn_impl.hpp"

namespace roommate::core::quic {

Status Conn::Impl::setup_h3() {
  if (h3 != nullptr) {
    return {};
  }
  if (ngtcp2_conn_get_streams_uni_left(conn) < 3) {
    return fail(Errc::quic);
  }
  nghttp3_callbacks c{};
  c.acked_stream_data = h3_acked_stream_data;
  c.recv_data = h3_recv_data;
  c.deferred_consume = h3_deferred_consume;
  c.recv_header = h3_recv_header;
  c.end_headers = h3_end_headers;
  c.end_stream = h3_end_stream;
  c.stop_sending = h3_stop_sending;
  c.reset_stream = h3_reset_stream;
  c.rand = h3_rand;

  nghttp3_settings s;
  nghttp3_settings_default(&s);
  s.h3_datagram = 1;
  s.enable_connect_protocol = is_server ? 1 : 0;
  s.qpack_max_dtable_capacity = 0;
  s.qpack_blocked_streams = 0;

  const nghttp3_mem* mem = nghttp3_mem_default();
  const int rv = is_server ? nghttp3_conn_server_new(&h3, &c, &s, mem, this)
                           : nghttp3_conn_client_new(&h3, &c, &s, mem, this);
  if (rv != 0) {
    return fail(Errc::quic);
  }
  if (is_server) {
    const auto* params = ngtcp2_conn_get_local_transport_params(conn);
    nghttp3_conn_set_max_client_streams_bidi(h3, params->initial_max_streams_bidi);
  }
  std::int64_t ctrl = 0, enc = 0, dec = 0;
  if (ngtcp2_conn_open_uni_stream(conn, &ctrl, nullptr) != 0 || nghttp3_conn_bind_control_stream(h3, ctrl) != 0 ||
      ngtcp2_conn_open_uni_stream(conn, &enc, nullptr) != 0 || ngtcp2_conn_open_uni_stream(conn, &dec, nullptr) != 0 ||
      nghttp3_conn_bind_qpack_streams(h3, enc, dec) != 0) {
    return fail(Errc::quic);
  }
  return {};
}

Status Conn::Impl::submit_request() {
  if (h3 == nullptr || !pending_request) {
    return {};
  }
  QuicRequest r = std::move(*pending_request);
  pending_request.reset();
  if (ngtcp2_conn_open_bidi_stream(conn, &stream_id, nullptr) != 0) {
    return fail(Errc::quic);
  }
  const std::array<nghttp3_nv, 7> nva = {
      make_nv(":method", "CONNECT"),     make_nv(":protocol", r.protocol), make_nv(":scheme", "https"),
      make_nv(":authority", r.authority), make_nv(":path", r.path),         make_nv("capsule-protocol", "?1"),
      make_nv(session_header, r.session),
  };
  nghttp3_data_reader dr{h3_read_data};
  if (nghttp3_conn_submit_request(h3, stream_id, nva.data(), nva.size(), &dr, nullptr) != 0) {
    return fail(Errc::quic);
  }
  body_started = true;
  return {};
}

void Conn::Impl::on_end_headers() {
  if (is_server) {
    if (body_started) {
      return;
    }
    const bool ok = req.method == "CONNECT" && req.protocol == connect_ip_protocol && cb.on_request &&
                    cb.on_request(req);
    if (closed) {
      return;
    }
    if (!ok) {
      close_app(NGHTTP3_H3_REQUEST_REJECTED);
      return;
    }
    const std::array<nghttp3_nv, 2> nva = {make_nv(":status", "200"), make_nv("capsule-protocol", "?1")};
    nghttp3_data_reader dr{h3_read_data};
    if (nghttp3_conn_submit_response(h3, stream_id, nva.data(), nva.size(), &dr) != 0) {
      fail_conn(NGTCP2_ERR_INTERNAL);
      return;
    }
    body_started = true;
    tunnel = true;
    return;
  }
  tunnel = status == 200;
  if (cb.on_response) {
    cb.on_response(status);
  }
  if (!tunnel && !closed) {
    close_app(NGHTTP3_H3_NO_ERROR);
  }
}

void Conn::Impl::consume(std::int64_t sid, std::size_t n) {
  ngtcp2_conn_extend_max_stream_offset(conn, sid, n);
  ngtcp2_conn_extend_max_offset(conn, n);
}

void Conn::Impl::on_rx_data(std::span<const std::uint8_t> data) {
  rx.insert(rx.end(), data.begin(), data.end());
  std::size_t off = 0;
  while (off < rx.size()) {
    std::span<const std::uint8_t> rest(rx.data() + off, rx.size() - off);
    auto t = varint::decode(rest);
    if (!t) {
      break;
    }
    auto l = varint::decode(rest.subspan(t->size));
    if (!l) {
      break;
    }
    if (l->value > capsule::max_capsule_value) {
      close_app(NGHTTP3_H3_MESSAGE_ERROR);
      return;
    }
    const std::size_t hdr = t->size + l->size;
    const auto len = static_cast<std::size_t>(l->value);
    if (rest.size() < hdr + len) {
      break;
    }
    if (cb.on_capsule) {
      cb.on_capsule(capsule::View{t->value, rest.subspan(hdr, len)});
    }
    if (closed) {
      return;
    }
    off += hdr + len;
  }
  rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(off));
}

void Conn::Impl::on_dgram(std::span<const std::uint8_t> data) {
  auto q = varint::decode(data);
  if (!q || !tunnel || stream_id < 0 || q->value != static_cast<std::uint64_t>(stream_id) / 4) {
    ++stats.datagrams_dropped;
    return;
  }
  ++stats.datagrams_received;
  if (cb.on_datagram) {
    cb.on_datagram(data.subspan(q->size));
  }
}

nghttp3_ssize Conn::Impl::read_body(nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags) {
  (void)pflags;
  std::size_t n = 0;
  while (n < veccnt && tx_unsent < tx_chunks.size()) {
    auto& c = tx_chunks[tx_unsent++];
    vec[n].base = c.data();
    vec[n].len = c.size();
    ++n;
  }
  if (n == 0) {
    return NGHTTP3_ERR_WOULDBLOCK;
  }
  return static_cast<nghttp3_ssize>(n);
}

void Conn::Impl::on_body_acked(std::uint64_t n) {
  auto left = static_cast<std::size_t>(n);
  while (left > 0 && !tx_chunks.empty()) {
    auto& c = tx_chunks.front();
    const std::size_t rem = c.size() - tx_front_acked;
    if (left < rem) {
      tx_front_acked += left;
      return;
    }
    left -= rem;
    tx_chunks.pop_front();
    tx_front_acked = 0;
    if (tx_unsent > 0) {
      --tx_unsent;
    }
  }
}

void Conn::Impl::queue_capsules(std::span<const std::uint8_t> data) {
  if (closed || data.empty()) {
    return;
  }
  tx_chunks.emplace_back(data.begin(), data.end());
  if (body_started && h3 != nullptr) {
    nghttp3_conn_resume_stream(h3, stream_id);
  }
  if (!in_read) {
    write();
  }
}

}
