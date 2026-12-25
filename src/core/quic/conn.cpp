#include "callbacks.hpp"
#include "conn_impl.hpp"

#include "core/base/crypto.hpp"
#include "core/base/pin.hpp"
#include "core/base/varint.hpp"

namespace roommate::core::quic {

namespace {

ngtcp2_transport_params transport_params(bool is_server, std::chrono::seconds idle) {
  ngtcp2_transport_params p;
  ngtcp2_transport_params_default(&p);
  // The least; each stream gets its share as it opens (ReceiveWindow).
  p.initial_max_stream_data_bidi_local = receive_limits.least;
  p.initial_max_stream_data_bidi_remote = receive_limits.least;
  p.initial_max_stream_data_uni = 1 << 16;
  p.initial_max_data = 16 << 20;
  p.initial_max_streams_bidi = is_server ? server_max_streams : 0;
  p.initial_max_streams_uni = 3;
  p.max_idle_timeout = static_cast<ngtcp2_duration>(idle.count()) * NGTCP2_SECONDS;
  p.max_datagram_frame_size = max_datagram_frame;
  p.active_connection_id_limit = 4;
  return p;
}

ngtcp2_settings quic_settings() {
  ngtcp2_settings s;
  ngtcp2_settings_default(&s);
  s.initial_ts = timestamp();
  s.max_tx_udp_payload_size = max_udp_payload;
  s.no_tx_udp_payload_size_shaping = 1;
  s.no_pmtud = 1;
  s.cc_algo = NGTCP2_CC_ALGO_BBR;
  return s;
}

}

Status Conn::Impl::init_ssl() {
  ssl = SSL_new(static_cast<SSL_CTX*>(tls->native()));
  if (ssl == nullptr) {
    return fail(Errc::tls);
  }
  ref.get_conn = conn_of;
  ref.user_data = this;
  SSL_set_app_data(ssl, &ref);
  return {};
}

Status Conn::Impl::init_client(const ClientConfig& cfg) {
  local = cfg.local;
  remote = cfg.remote;
  if (auto s = init_ssl(); !s) {
    return s;
  }
  SSL_set_connect_state(ssl);
  const std::array<std::uint8_t, 3> protos = {2, 'h', '3'};
  SSL_set_alpn_protos(ssl, protos.data(), protos.size());
  if (!cfg.sni.empty()) {
    if (sendable_name(cfg.sni)) {
      SSL_set_tlsext_host_name(ssl, cfg.sni.c_str());
    }
    X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), cfg.sni.data(), cfg.sni.size());
  }

  ngtcp2_cid dcid, scid;
  dcid.datalen = scid_len;
  crypto::random_bytes({dcid.data, dcid.datalen});
  scid.datalen = scid_len;
  crypto::random_bytes({scid.data, scid.datalen});

  ngtcp2_settings settings = quic_settings();
  if (!cfg.token.empty()) {
    settings.token = cfg.token.data();
    settings.tokenlen = cfg.token.size();
  }
  ngtcp2_transport_params params = transport_params(is_server, cfg.idle_timeout);

  ngtcp2_path path{as_addr(local), as_addr(remote), nullptr};
  auto callbacks = quic_callbacks(is_server);
  if (ngtcp2_conn_client_new(&conn, &dcid, &scid, &path, NGTCP2_PROTO_VER_V1, &callbacks, &settings, &params, nullptr,
                             this) != 0) {
    return fail(Errc::quic);
  }
  ngtcp2_conn_set_tls_native_handle(conn, ssl);
  ngtcp2_conn_set_keep_alive_timeout(conn, static_cast<ngtcp2_duration>(cfg.keep_alive.count()) * NGTCP2_MILLISECONDS);
  return {};
}

Status Conn::Impl::init_server(const ServerConfig& cfg) {
  local = cfg.local;
  remote = cfg.remote;
  ngtcp2_pkt_hd hd;
  if (ngtcp2_accept(&hd, cfg.initial_packet.data(), cfg.initial_packet.size()) != 0) {
    return fail(Errc::malformed);
  }
  if (cfg.static_secret.size() != static_secret.size()) {
    return fail(Errc::invalid_argument);
  }
  std::memcpy(static_secret.data(), cfg.static_secret.data(), static_secret.size());
  if (auto s = init_ssl(); !s) {
    return s;
  }
  SSL_set_accept_state(ssl);

  ngtcp2_cid scid;
  scid.datalen = scid_len;
  crypto::random_bytes({scid.data, scid.datalen});

  ngtcp2_settings settings = quic_settings();
  settings.token = hd.token;
  settings.tokenlen = hd.tokenlen;
  settings.token_type = NGTCP2_TOKEN_TYPE_NEW_TOKEN;

  ngtcp2_transport_params params = transport_params(is_server, cfg.idle_timeout);
  params.original_dcid = hd.dcid;
  params.original_dcid_present = 1;
  params.stateless_reset_token_present = 1;
  if (ngtcp2_crypto_generate_stateless_reset_token(params.stateless_reset_token, static_secret.data(),
                                                   static_secret.size(), &scid) != 0) {
    return fail(Errc::quic);
  }

  ngtcp2_path path{as_addr(local), as_addr(remote), nullptr};
  auto callbacks = quic_callbacks(is_server);
  if (ngtcp2_conn_server_new(&conn, &hd.scid, &scid, &path, hd.version, &callbacks, &settings, &params, nullptr,
                             this) != 0) {
    return fail(Errc::quic);
  }
  ngtcp2_conn_set_tls_native_handle(conn, ssl);
  ngtcp2_conn_set_keep_alive_timeout(conn, static_cast<ngtcp2_duration>(cfg.keep_alive.count()) * NGTCP2_MILLISECONDS);
  cids.push_back(cid_key(hd.dcid));
  cids.push_back(cid_key(scid));
  return {};
}

bool Conn::Impl::on_handshake_done() {
  if (!setup_h3()) {
    return false;
  }
  if (cb.on_ready) {
    cb.on_ready();
  }
  return is_server || !pending_request || submit_request();
}

bool Conn::Impl::new_cid(ngtcp2_cid& cid, ngtcp2_stateless_reset_token& token, std::size_t len) {
  crypto::random_bytes({cid.data, len});
  cid.datalen = len;
  if (!is_server) {
    crypto::random_bytes(token.data);
    return true;
  }
  if (ngtcp2_crypto_generate_stateless_reset_token(token.data, static_secret.data(), static_secret.size(), &cid) != 0) {
    return false;
  }
  auto key = cid_key(cid);
  cids.push_back(key);
  if (cb.on_cid_new) {
    cb.on_cid_new(key);
  }
  return true;
}

void Conn::Impl::retire_cid(const ngtcp2_cid& cid) {
  if (!is_server) {
    return;
  }
  auto key = cid_key(cid);
  std::erase(cids, key);
  if (cb.on_cid_retired) {
    cb.on_cid_retired(key);
  }
}

bool Conn::Impl::queue_datagram(std::span<const std::uint8_t> packet) {
  if (closed || !tunnel) {
    ++stats.datagrams_dropped;
    return false;
  }
  if (dgram_queue.size() >= datagram_queue_limit) {
    ++stats.datagrams_dropped;
    return false;
  }
  std::vector<std::uint8_t> d(varint::size_of(static_cast<std::uint64_t>(stream_id) / 4) + 1 + packet.size());
  auto n = varint::encode(static_cast<std::uint64_t>(stream_id) / 4, d);
  d[*n] = 0;
  std::memcpy(d.data() + *n + 1, packet.data(), packet.size());
  dgram_queue.push_back(std::move(d));
  if (dgram_queue.size() == 1 && !in_read) {
    write();
  }
  return true;
}

void Conn::Impl::send_packet(std::span<const std::uint8_t> data) {
  ++stats.packets_sent;
  if (cb.send) {
    cb.send(data, remote);
  }
}

void Conn::Impl::write() {
  if (closed || conn == nullptr) {
    return;
  }
  if (ngtcp2_conn_in_closing_period(conn) || ngtcp2_conn_in_draining_period(conn)) {
    return;
  }
  ngtcp2_path_storage ps;
  ngtcp2_path_storage_zero(&ps);
  ngtcp2_pkt_info pi{};
  const auto ts = timestamp();
  // One burst, then the timer waits until the next one is due. A whole congestion window at once would
  // overflow buffers on the way, and the loss would slow the connection down.
  const std::size_t burst = ngtcp2_conn_get_send_quantum2(conn);
  std::size_t sent = 0;
  while (sent < burst) {
    if (tunnel && !dgram_queue.empty()) {
      auto& d = dgram_queue.front();
      int accepted = 0;
      ngtcp2_vec v{d.data(), d.size()};
      auto nw = ngtcp2_conn_writev_datagram(conn, &ps.path, &pi, txbuf.data(), txbuf.size(), &accepted,
                                            NGTCP2_WRITE_DATAGRAM_FLAG_MORE, 0, &v, 1, ts);
      if (accepted != 0) {
        ++stats.datagrams_sent;
        dgram_queue.pop_front();
      }
      if (nw == NGTCP2_ERR_WRITE_MORE) {
        continue;
      }
      if (nw < 0) {
        if (nw == NGTCP2_ERR_INVALID_ARGUMENT || nw == NGTCP2_ERR_INVALID_STATE) {
          if (accepted == 0) {
            ++stats.datagrams_dropped;
            dgram_queue.pop_front();
          }
          continue;
        }
        fail_conn(static_cast<int>(nw));
        return;
      }
      if (nw == 0) {
        break;
      }
      send_packet({txbuf.data(), static_cast<std::size_t>(nw)});
      sent += static_cast<std::size_t>(nw);
      continue;
    }

    std::int64_t sid = -1;
    int fin = 0;
    std::array<nghttp3_vec, 16> vec{};
    nghttp3_ssize cnt = 0;
    if (h3 != nullptr && ngtcp2_conn_get_max_data_left(conn) > 0) {
      cnt = nghttp3_conn_writev_stream(h3, &sid, &fin, vec.data(), vec.size());
      if (cnt < 0) {
        ngtcp2_ccerr_set_application_error(&last_error, nghttp3_err_infer_quic_app_error_code(static_cast<int>(cnt)),
                                           nullptr, 0);
        fail_conn(NGTCP2_ERR_CALLBACK_FAILURE);
        return;
      }
    }
    ngtcp2_ssize ndatalen = -1;
    std::uint32_t flags = NGTCP2_WRITE_STREAM_FLAG_MORE;
    if (fin != 0) {
      flags |= NGTCP2_WRITE_STREAM_FLAG_FIN;
    }
    auto nw =
        ngtcp2_conn_writev_stream(conn, &ps.path, &pi, txbuf.data(), txbuf.size(), &ndatalen, flags, sid,
                                  reinterpret_cast<const ngtcp2_vec*>(vec.data()), static_cast<std::size_t>(cnt), ts);
    if (nw < 0) {
      if (nw == NGTCP2_ERR_STREAM_DATA_BLOCKED) {
        nghttp3_conn_block_stream(h3, sid);
        continue;
      }
      if (nw == NGTCP2_ERR_STREAM_SHUT_WR) {
        nghttp3_conn_shutdown_stream_write(h3, sid);
        continue;
      }
      if (nw == NGTCP2_ERR_WRITE_MORE) {
        if (nghttp3_conn_add_write_offset(h3, sid, static_cast<std::uint64_t>(ndatalen)) != 0) {
          fail_conn(NGTCP2_ERR_INTERNAL);
          return;
        }
        continue;
      }
      fail_conn(static_cast<int>(nw));
      return;
    }
    if (ndatalen >= 0 && sid >= 0) {
      if (nghttp3_conn_add_write_offset(h3, sid, static_cast<std::uint64_t>(ndatalen)) != 0) {
        fail_conn(NGTCP2_ERR_INTERNAL);
        return;
      }
    }
    if (nw == 0) {
      break;
    }
    send_packet({txbuf.data(), static_cast<std::size_t>(nw)});
    sent += static_cast<std::size_t>(nw);
  }
  ngtcp2_conn_update_pkt_tx_time(conn, ts);
  arm_timer();
}

void Conn::Impl::arm_timer() {
  if (closed) {
    return;
  }
  const auto expiry = ngtcp2_conn_get_expiry(conn);
  const auto now = timestamp();
  std::uint64_t ms = 0;
  // Sending may have made room in a stream: its owner hears that at once, from on_timer().
  if (events.empty() && expiry > now) {
    ms = (expiry - now + 999999) / 1000000;
  }
  const auto alive = lifetime.watch();
  timer.start(std::chrono::milliseconds(ms), [this, alive] {
    if (alive) {
      on_timer();
    }
  });
}

void Conn::Impl::on_timer() {
  if (closed) {
    return;
  }
  const int rv = ngtcp2_conn_handle_expiry(conn, timestamp());
  if (rv == NGTCP2_ERR_IDLE_CLOSE) {
    finish(Errc::closed);
    return;
  }
  if (rv != 0) {
    fail_conn(rv);
    return;
  }
  if (!deliver() || closed) {
    return;
  }
  write();
}

void Conn::Impl::on_packet(std::span<const std::uint8_t> pkt, const Address& from) {
  if (closed) {
    return;
  }
  ++stats.packets_received;
  ngtcp2_path path{as_addr(local), as_addr(from), nullptr};
  ngtcp2_pkt_info pi{};
  in_read = true;
  const int rv = ngtcp2_conn_read_pkt(conn, &path, &pi, pkt.data(), pkt.size(), timestamp());
  in_read = false;
  if (closed) {
    return;
  }
  if (pending_close) {
    auto code = *pending_close;
    pending_close.reset();
    close_app(code);
    return;
  }
  if (rv != 0) {
    if (rv == NGTCP2_ERR_DRAINING || rv == NGTCP2_ERR_DROP_CONN) {
      finish(Errc::closed);
      return;
    }
    if (rv == NGTCP2_ERR_CRYPTO && last_error.error_code == 0) {
      ngtcp2_ccerr_set_tls_alert(&last_error, ngtcp2_conn_get_tls_alert(conn), nullptr, 0);
    }
    fail_conn(rv);
    return;
  }
  remote = from;
  if (!deliver() || closed) {
    return;
  }
  write();
}

void Conn::Impl::fail_conn(int liberr) {
  if (closed) {
    return;
  }
  if (last_error.error_code == 0 && last_error.type == NGTCP2_CCERR_TYPE_TRANSPORT) {
    ngtcp2_ccerr_set_liberr(&last_error, liberr, nullptr, 0);
  }
  close_app(last_error.error_code);
}

void Conn::Impl::close_app(std::uint64_t code) {
  if (closed) {
    return;
  }
  if (in_read) {
    if (!pending_close) {
      pending_close = code;
    }
    return;
  }
  if (last_error.error_code == 0) {
    ngtcp2_ccerr_set_application_error(&last_error, code, nullptr, 0);
  }
  if (conn != nullptr && !ngtcp2_conn_in_closing_period(conn) && !ngtcp2_conn_in_draining_period(conn)) {
    ngtcp2_path_storage ps;
    ngtcp2_path_storage_zero(&ps);
    ngtcp2_pkt_info pi{};
    auto nw =
        ngtcp2_conn_write_connection_close(conn, &ps.path, &pi, txbuf.data(), txbuf.size(), &last_error, timestamp());
    if (nw > 0) {
      send_packet({txbuf.data(), static_cast<std::size_t>(nw)});
    }
  }
  finish(Errc::closed);
}

void Conn::Impl::finish(Errc e) {
  if (closed) {
    return;
  }
  closed = true;
  tunnel = false;
  timer.stop();
  dgram_queue.clear();
  const auto alive = lifetime.watch();
  loop.post([this, alive, e] {
    if (alive && !notified) {
      notified = true;
      if (cb.on_closed) {
        cb.on_closed(e);
      }
    }
  });
}

Conn::Conn(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Conn::~Conn() = default;

Result<std::unique_ptr<Conn>> Conn::client(Loop& loop, std::shared_ptr<TlsContext> tls, ClientConfig cfg,
                                           ConnCallbacks cb) {
  auto impl = std::make_unique<Impl>(loop, std::move(tls), std::move(cb), false);
  if (auto s = impl->init_client(cfg); !s) {
    return fail(s.error());
  }
  std::unique_ptr<Conn> c(new Conn(std::move(impl)));
  c->impl_->write();
  return c;
}

Result<std::unique_ptr<Conn>> Conn::server(Loop& loop, std::shared_ptr<TlsContext> tls, ServerConfig cfg,
                                           ConnCallbacks cb) {
  auto impl = std::make_unique<Impl>(loop, std::move(tls), std::move(cb), true);
  if (auto s = impl->init_server(cfg); !s) {
    return fail(s.error());
  }
  std::unique_ptr<Conn> c(new Conn(std::move(impl)));
  c->impl_->on_packet(cfg.initial_packet, cfg.remote);
  return c;
}

void Conn::on_packet(std::span<const std::uint8_t> pkt, const Address& remote) { impl_->on_packet(pkt, remote); }

Status Conn::submit_connect_ip(QuicRequest req) {
  if (impl_->is_server || impl_->stream_id >= 0 || impl_->closed) {
    return fail(Errc::invalid_argument);
  }
  impl_->pending_request = std::move(req);
  if (impl_->h3 != nullptr) {
    if (auto s = impl_->submit_request(); !s) {
      return s;
    }
    impl_->write();
  }
  return {};
}

void Conn::send_capsules(std::span<const std::uint8_t> capsules) { impl_->queue_capsules(capsules); }

bool Conn::send_datagram(std::span<const std::uint8_t> packet) { return impl_->queue_datagram(packet); }

void Conn::close() { impl_->close_app(NGHTTP3_H3_NO_ERROR); }

bool Conn::closed() const noexcept { return impl_->closed; }

bool Conn::tunnel_open() const noexcept { return impl_->tunnel; }

std::vector<std::string> Conn::cids() const { return impl_->cids; }

const ConnStats& Conn::stats() const noexcept { return impl_->stats; }

}
