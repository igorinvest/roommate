// TCP streams beside the connect-ip tunnel: plain CONNECT a.b.c.d:port over HTTP/3, one
// bidirectional QUIC stream per TCP flow. Mirrors core_h2: callbacks from ngtcp2/nghttp3 only record
// events; deliver() hands them to the owner once the library has returned.

#include "callbacks.hpp"
#include "conn_impl.hpp"

#include <string>

namespace roommate::core::quic {

void Conn::Impl::reject_stream(std::int64_t sid, std::uint64_t code) {
  ngtcp2_conn_shutdown_stream(conn, 0, sid, code);
}

void Conn::Impl::on_headers_done(std::int64_t sid) {
  if (!is_server) {
    if (sid == stream_id) {
      on_end_headers();
      return;
    }
    auto it = tcp.find(sid);
    if (it == tcp.end() || it->second.open || it->second.refused) {
      return;
    }
    auto& st = it->second;
    StreamEvent e(StreamEvent::Kind::response, sid);
    e.status = st.status;
    events.push_back(std::move(e));
    if (st.status >= 200 && st.status < 300) {
      st.open = true;
    } else {
      st.refused = true;
      reject_stream(sid, NGHTTP3_H3_REQUEST_CANCELLED);
    }
    return;
  }
  if (sid == stream_id || tcp.contains(sid)) {
    return;
  }
  auto it = heads.find(sid);
  if (it == heads.end()) {
    return;
  }
  QuicRequest r = std::move(it->second);
  heads.erase(it);
  if (r.method == "CONNECT" && r.protocol == connect_ip_protocol && stream_id < 0) {
    stream_id = sid;
    req = std::move(r);
    on_end_headers();
    return;
  }
  if (r.method == "CONNECT" && r.protocol.empty() && !r.authority.empty() && tunnel && handlers.on_connect) {
    add_tcp(sid);
    StreamEvent e(StreamEvent::Kind::connect, sid);
    e.authority = std::move(r.authority);
    events.push_back(std::move(e));
    return;
  }
  reject_stream(sid, NGHTTP3_H3_REQUEST_REJECTED);
}

void Conn::Impl::on_tcp_data(std::int64_t sid, std::span<const std::uint8_t> data) {
  auto it = tcp.find(sid);
  if (it == tcp.end() || it->second.refused) {
    consume(sid, data.size());
    return;
  }
  it->second.window.received(data.size(), std::chrono::steady_clock::now());
  ngtcp2_conn_extend_max_offset(conn, unread.received(data.size(), receive_limits.total));
  StreamEvent e(StreamEvent::Kind::data, sid);
  e.data.assign(data.begin(), data.end());
  events.push_back(std::move(e));
}

void Conn::Impl::on_h3_end(std::int64_t sid) {
  if (auto it = tcp.find(sid); it != tcp.end() && !it->second.refused) {
    events.emplace_back(StreamEvent::Kind::fin, sid);
  }
}

void Conn::Impl::on_tcp_acked(std::int64_t sid, std::uint64_t n) {
  auto it = tcp.find(sid);
  if (it == tcp.end()) {
    return;
  }
  auto& st = it->second;
  auto left = static_cast<std::size_t>(n);
  while (left > 0 && !st.tx.empty()) {
    const std::size_t rem = st.tx.front().size() - st.tx_front_acked;
    const std::size_t take = std::min(left, rem);
    left -= take;
    if (take < rem) {
      st.tx_front_acked += take;
      break;
    }
    st.tx.pop_front();
    st.tx_front_acked = 0;
    if (st.tx_unsent > 0) {
      --st.tx_unsent;
    }
  }
}

void Conn::Impl::on_tcp_closed(std::int64_t sid) {
  auto it = tcp.find(sid);
  if (it == tcp.end()) {
    return;
  }
  // Bytes the owner never took no longer count.
  ngtcp2_conn_extend_max_offset(conn, unread.taken(it->second.window.unread(), receive_limits.total));
  tcp_queued -= it->second.tx_bytes;
  const bool tell = !it->second.refused || !is_server;
  tcp.erase(it);
  if (tell) {
    events.emplace_back(StreamEvent::Kind::closed, sid);
  }
}

nghttp3_ssize Conn::Impl::read_tcp(std::int64_t sid, nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags) {
  auto it = tcp.find(sid);
  if (it == tcp.end()) {
    *pflags |= NGHTTP3_DATA_FLAG_EOF;
    return 0;
  }
  auto& st = it->second;
  std::size_t n = 0;
  while (n < veccnt && st.tx_unsent < st.tx.size()) {
    auto& c = st.tx[st.tx_unsent++];
    vec[n].base = c.data();
    vec[n].len = c.size();
    st.tx_bytes -= c.size();
    tcp_queued -= c.size();
    ++n;
  }
  if (st.blocked && st.tx_bytes < queue_limit(st)) {
    st.blocked = false;
    events.emplace_back(StreamEvent::Kind::writable, sid);
  }
  if (st.fin_queued && st.tx_unsent == st.tx.size()) {
    *pflags |= NGHTTP3_DATA_FLAG_EOF;
    return static_cast<nghttp3_ssize>(n);
  }
  if (n == 0) {
    return NGHTTP3_ERR_WOULDBLOCK;
  }
  return static_cast<nghttp3_ssize>(n);
}

bool Conn::Impl::deliver() {
  if (delivering) {
    return true;
  }
  delivering = true;
  const auto alive = lifetime.watch();
  while (!events.empty()) {
    auto batch = std::move(events);
    events.clear();
    for (auto& e : batch) {
      if (!alive) {
        return false;
      }
      switch (e.kind) {
        case StreamEvent::Kind::connect:
          if (auto f = handlers.on_connect) {
            f(e.id, e.authority);
          }
          break;
        case StreamEvent::Kind::response:
          if (auto f = handlers.on_response) {
            f(e.id, e.status);
          }
          break;
        case StreamEvent::Kind::data:
          if (auto f = handlers.on_data) {
            f(e.id, e.data);
          }
          break;
        case StreamEvent::Kind::fin:
          if (auto f = handlers.on_fin) {
            f(e.id);
          }
          break;
        case StreamEvent::Kind::closed:
          if (auto f = handlers.on_closed) {
            f(e.id);
          }
          break;
        case StreamEvent::Kind::writable:
          if (auto f = handlers.on_writable) {
            f(e.id);
          }
          break;
      }
    }
  }
  if (!alive) {
    return false;
  }
  delivering = false;
  return true;
}

void Conn::set_handlers(StreamHandlers handlers) { impl_->handlers = std::move(handlers); }

Result<StreamId> Conn::open(std::string_view authority) {
  auto& s = *impl_;
  if (s.is_server || s.closed || s.h3 == nullptr || !s.tunnel || authority.empty()) {
    return fail(Errc::closed);
  }
  std::int64_t sid = -1;
  if (ngtcp2_conn_open_bidi_stream(s.conn, &sid, nullptr) != 0) {
    return fail(Errc::rejected);
  }
  const std::array<nghttp3_nv, 2> nva = {make_nv(":method", "CONNECT"), make_nv(":authority", authority)};
  const nghttp3_data_reader dr = body_reader();
  s.add_tcp(sid);
  if (nghttp3_conn_submit_request(s.h3, sid, nva.data(), nva.size(), &dr, nullptr) != 0) {
    s.tcp.erase(sid);
    ngtcp2_conn_shutdown_stream(s.conn, 0, sid, NGHTTP3_H3_INTERNAL_ERROR);
    return fail(Errc::quic);
  }
  if (!s.in_read) {
    s.write();
  }
  return sid;
}

void Conn::accept(StreamId id) {
  auto& s = *impl_;
  auto it = s.tcp.find(id);
  if (!s.is_server || s.closed || it == s.tcp.end() || it->second.open || it->second.refused) {
    return;
  }
  const std::array<nghttp3_nv, 1> nva = {make_nv(":status", "200")};
  const nghttp3_data_reader dr = body_reader();
  if (nghttp3_conn_submit_response(s.h3, id, nva.data(), nva.size(), &dr) != 0) {
    reset(id);
    return;
  }
  it->second.open = true;
  if (!s.in_read) {
    s.write();
  }
}

void Conn::refuse(StreamId id, int status) {
  auto& s = *impl_;
  auto it = s.tcp.find(id);
  if (!s.is_server || s.closed || it == s.tcp.end() || it->second.open || it->second.refused) {
    return;
  }
  it->second.refused = true;
  const auto code = std::to_string(status);
  const std::array<nghttp3_nv, 1> nva = {make_nv(":status", code)};
  if (nghttp3_conn_submit_response(s.h3, id, nva.data(), nva.size(), nullptr) != 0) {
    s.reject_stream(id, NGHTTP3_H3_REQUEST_REJECTED);
  }
  if (!s.in_read) {
    s.write();
  }
}

bool Conn::write(StreamId id, std::span<const std::uint8_t> data) {
  auto& s = *impl_;
  auto it = s.tcp.find(id);
  if (s.closed || it == s.tcp.end() || it->second.refused || it->second.fin_queued) {
    return false;
  }
  auto& st = it->second;
  if (!data.empty()) {
    st.tx.emplace_back(data.begin(), data.end());
    st.tx_bytes += data.size();
    s.tcp_queued += data.size();
    nghttp3_conn_resume_stream(s.h3, id);
    if (!s.in_read) {
      s.write();
    }
  }
  if (st.tx_bytes >= s.queue_limit(st)) {
    st.blocked = true;
    return false;
  }
  return true;
}

void Conn::finish(StreamId id) {
  auto& s = *impl_;
  auto it = s.tcp.find(id);
  if (s.closed || it == s.tcp.end() || it->second.fin_queued) {
    return;
  }
  it->second.fin_queued = true;
  nghttp3_conn_resume_stream(s.h3, id);
  if (!s.in_read) {
    s.write();
  }
}

void Conn::reset(StreamId id) {
  auto& s = *impl_;
  if (s.closed || !s.tcp.contains(id)) {
    return;
  }
  s.reject_stream(id, NGHTTP3_H3_REQUEST_CANCELLED);
  if (!s.in_read) {
    s.write();
  }
}

void Conn::consumed(StreamId id, std::size_t n) {
  auto& s = *impl_;
  auto it = s.tcp.find(id);
  if (s.closed || it == s.tcp.end() || n == 0) {
    return;
  }
  n = std::min(n, it->second.window.unread());
  const auto now = std::chrono::steady_clock::now();
  const auto more = it->second.window.taken(n, now, receive_limits, [&] { return s.held(id, now); });
  ngtcp2_conn_extend_max_stream_offset(s.conn, id, more);
  ngtcp2_conn_extend_max_offset(s.conn, s.unread.taken(n, receive_limits.total));
  if (!s.in_read) {
    s.write();
  }
}

std::size_t Conn::streams() const noexcept { return impl_->tcp.size(); }

}
