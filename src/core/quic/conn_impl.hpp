#pragma once

#include "core/quic/quic.hpp"

#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <optional>

#include <netinet/in.h>

#include <nghttp3/nghttp3.h>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_boringssl.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "core/base/crypto.hpp"
#include "core/base/varint.hpp"

namespace roommate::core::quic {

inline constexpr std::size_t scid_len = 18;
inline constexpr std::size_t max_udp_payload = 1452;
inline constexpr std::size_t datagram_queue_limit = 256;
inline constexpr std::uint64_t max_datagram_frame = 65535;
// TCP streams: per-stream and per-connection limits on bytes queued but not yet acknowledged.
inline constexpr std::size_t stream_queued_limit = 256 * 1024;
inline constexpr std::size_t streams_queued_limit = 8 * 1024 * 1024;
inline constexpr std::uint64_t server_max_streams = 300;

struct QuicStream {
  bool open = false;
  bool refused = false;
  int status = 0;
  std::deque<std::vector<std::uint8_t>> tx;
  std::size_t tx_unsent = 0;
  std::size_t tx_front_acked = 0;
  std::size_t tx_bytes = 0;
  bool fin_queued = false;
  bool blocked = false;
  std::size_t unconsumed = 0;
};

struct StreamEvent {
  enum class Kind : std::uint8_t { connect, response, data, fin, closed, writable };
  StreamEvent(Kind k, std::int64_t i) : kind(k), id(i) {}
  Kind kind;
  std::int64_t id;
  int status = 0;
  std::string authority;
  std::vector<std::uint8_t> data;
};

inline ngtcp2_tstamp timestamp() noexcept { return uv_hrtime(); }

inline void rand_cb(std::uint8_t* dest, std::size_t len, const ngtcp2_rand_ctx*) { crypto::random_bytes({dest, len}); }

inline std::string cid_key(const ngtcp2_cid& cid) {
  return std::string(reinterpret_cast<const char*>(cid.data), cid.datalen);
}

inline ngtcp2_addr as_addr(const Address& a) noexcept {
  return ngtcp2_addr{const_cast<sockaddr*>(a.get()), a.len};
}

inline std::string_view rcbuf_view(nghttp3_rcbuf* b) noexcept {
  auto v = nghttp3_rcbuf_get_buf(b);
  return {reinterpret_cast<const char*>(v.base), v.len};
}

inline nghttp3_nv make_nv(std::string_view name, std::string_view value) noexcept {
  return nghttp3_nv{reinterpret_cast<std::uint8_t*>(const_cast<char*>(name.data())),
                    reinterpret_cast<std::uint8_t*>(const_cast<char*>(value.data())), name.size(), value.size(),
                    NGHTTP3_NV_FLAG_NONE};
}

struct Conn::Impl {
  Impl(Loop& l, std::shared_ptr<TlsContext> t, ConnCallbacks c, bool server)
      : loop(l), tls(std::move(t)), cb(std::move(c)), is_server(server), timer(l) {}

  ~Impl() {
    *alive = false;
    if (h3 != nullptr) {
      nghttp3_conn_del(h3);
    }
    if (conn != nullptr) {
      ngtcp2_conn_del(conn);
    }
    if (ssl != nullptr) {
      SSL_free(ssl);
    }
  }

  Loop& loop;
  std::shared_ptr<TlsContext> tls;
  ConnCallbacks cb;
  bool is_server;
  Timer timer;

  ngtcp2_conn* conn = nullptr;
  nghttp3_conn* h3 = nullptr;
  SSL* ssl = nullptr;
  ngtcp2_crypto_conn_ref ref{};
  ngtcp2_ccerr last_error{};
  Address local;
  Address remote;

  std::int64_t stream_id = -1;
  bool body_started = false;
  bool tunnel = false;
  QuicRequest req;
  std::optional<QuicRequest> pending_request;
  int status = 0;

  std::deque<std::vector<std::uint8_t>> tx_chunks;
  std::size_t tx_unsent = 0;
  std::size_t tx_front_acked = 0;
  std::vector<std::uint8_t> rx;

  std::deque<std::vector<std::uint8_t>> dgram_queue;

  std::map<std::int64_t, QuicStream> tcp;
  std::map<std::int64_t, QuicRequest> heads;
  std::vector<StreamEvent> events;
  std::size_t tcp_queued = 0;
  bool delivering = false;

  std::vector<std::string> cids;
  std::array<std::uint8_t, 32> static_secret{};
  bool closed = false;
  bool notified = false;
  bool in_read = false;
  std::optional<std::uint64_t> pending_close;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  std::array<std::uint8_t, max_udp_payload> txbuf{};
  ConnStats stats;

  Status init_client(const ClientConfig& cfg);
  Status init_server(const ServerConfig& cfg);
  Status init_ssl();
  Status setup_h3();
  Status submit_request();

  void on_packet(std::span<const std::uint8_t> pkt, const Address& from);
  void write();
  void send_packet(std::span<const std::uint8_t> data);
  void arm_timer();
  void on_timer();
  void fail_conn(int liberr);
  void close_app(std::uint64_t code);
  void finish(Errc e);

  void queue_capsules(std::span<const std::uint8_t> data);
  bool queue_datagram(std::span<const std::uint8_t> packet);
  void on_rx_data(std::span<const std::uint8_t> data);
  void consume(std::int64_t sid, std::size_t n);
  nghttp3_ssize read_body(nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags);
  void on_body_acked(std::uint64_t n);
  void on_end_headers();
  void on_dgram(std::span<const std::uint8_t> data);

  void on_headers_done(std::int64_t sid);
  void on_tcp_data(std::int64_t sid, std::span<const std::uint8_t> data);
  void on_tcp_acked(std::int64_t sid, std::uint64_t n);
  void on_tcp_closed(std::int64_t sid);
  nghttp3_ssize read_tcp(std::int64_t sid, nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags);
  void reject_stream(std::int64_t sid, std::uint64_t code);
  // Hands recorded stream events to the owner. False when the owner destroyed the connection.
  bool deliver();

  static Impl* of(void* user) { return static_cast<Impl*>(user); }

  static ngtcp2_conn* get_conn(ngtcp2_crypto_conn_ref* r) { return static_cast<Impl*>(r->user_data)->conn; }

  static int cb_handshake_completed(ngtcp2_conn*, void* u) {
    auto* s = of(u);
    if (!s->setup_h3()) {
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    if (s->cb.on_ready) {
      s->cb.on_ready();
    }
    if (!s->is_server && s->pending_request && !s->submit_request()) {
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
  }

  static int cb_recv_stream_data(ngtcp2_conn*, std::uint32_t flags, std::int64_t sid, std::uint64_t,
                                 const std::uint8_t* data, std::size_t len, void* u, void*) {
    auto* s = of(u);
    if (s->h3 == nullptr) {
      return 0;
    }
    auto n = nghttp3_conn_read_stream2(s->h3, sid, data, len, (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0,
                                       ngtcp2_conn_get_timestamp(s->conn));
    if (n < 0) {
      ngtcp2_ccerr_set_application_error(&s->last_error,
                                         nghttp3_err_infer_quic_app_error_code(static_cast<int>(n)), nullptr, 0);
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    s->consume(sid, static_cast<std::size_t>(n));
    return 0;
  }

  static int cb_acked_stream_data_offset(ngtcp2_conn*, std::int64_t sid, std::uint64_t, std::uint64_t len, void* u,
                                         void*) {
    auto* s = of(u);
    if (s->h3 != nullptr && nghttp3_conn_add_ack_offset(s->h3, sid, len) != 0) {
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
  }

  static int cb_stream_close(ngtcp2_conn*, std::uint32_t flags, std::int64_t sid, std::uint64_t app_error_code,
                             void* u, void*) {
    auto* s = of(u);
    if (s->h3 == nullptr) {
      return 0;
    }
    if ((flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET) == 0) {
      app_error_code = NGHTTP3_H3_NO_ERROR;
    }
    const int rv = nghttp3_conn_close_stream(s->h3, sid, app_error_code);
    if (rv != 0 && rv != NGHTTP3_ERR_STREAM_NOT_FOUND) {
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    if (s->tcp.contains(sid)) {
      s->on_tcp_closed(sid);
    }
    s->heads.erase(sid);
    if (s->is_server && (sid & 0x3) == 0 && sid != s->stream_id) {
      ngtcp2_conn_extend_max_streams_bidi(s->conn, 1);
    }
    if (sid == s->stream_id) {
      s->close_app(NGHTTP3_H3_NO_ERROR);
    }
    return 0;
  }

  static int cb_stream_reset(ngtcp2_conn*, std::int64_t sid, std::uint64_t, std::uint64_t, void* u, void*) {
    auto* s = of(u);
    if (s->h3 != nullptr && nghttp3_conn_shutdown_stream_read(s->h3, sid) != 0) {
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
  }

  static int cb_extend_max_remote_streams_bidi(ngtcp2_conn*, std::uint64_t max, void* u) {
    auto* s = of(u);
    if (s->h3 != nullptr) {
      nghttp3_conn_set_max_client_streams_bidi(s->h3, max);
    }
    return 0;
  }

  static int cb_extend_max_stream_data(ngtcp2_conn*, std::int64_t sid, std::uint64_t, void* u, void*) {
    auto* s = of(u);
    if (s->h3 != nullptr && nghttp3_conn_unblock_stream(s->h3, sid) != 0) {
      return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
  }

  static int cb_get_new_connection_id(ngtcp2_conn*, ngtcp2_cid* cid, ngtcp2_stateless_reset_token* token,
                                      std::size_t len, void* u) {
    auto* s = of(u);
    crypto::random_bytes({cid->data, len});
    cid->datalen = len;
    if (s->is_server) {
      if (ngtcp2_crypto_generate_stateless_reset_token(token->data, s->static_secret.data(),
                                                       s->static_secret.size(), cid) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
      }
      auto key = cid_key(*cid);
      s->cids.push_back(key);
      if (s->cb.on_cid_new) {
        s->cb.on_cid_new(key);
      }
    } else {
      crypto::random_bytes(token->data);
    }
    return 0;
  }

  static int cb_remove_connection_id(ngtcp2_conn*, const ngtcp2_cid* cid, void* u) {
    auto* s = of(u);
    if (s->is_server) {
      auto key = cid_key(*cid);
      std::erase(s->cids, key);
      if (s->cb.on_cid_retired) {
        s->cb.on_cid_retired(key);
      }
    }
    return 0;
  }

  static int cb_recv_datagram(ngtcp2_conn*, std::uint32_t, const std::uint8_t* data, std::size_t len, void* u) {
    of(u)->on_dgram({data, len});
    return 0;
  }

  static int h3_acked_stream_data(nghttp3_conn*, std::int64_t sid, std::uint64_t len, void* u, void*) {
    auto* s = of(u);
    if (sid == s->stream_id) {
      s->on_body_acked(len);
    } else {
      s->on_tcp_acked(sid, len);
    }
    return 0;
  }

  static int h3_recv_data(nghttp3_conn*, std::int64_t sid, const std::uint8_t* data, std::size_t len, void* u,
                          void*) {
    auto* s = of(u);
    if (sid != s->stream_id) {
      s->on_tcp_data(sid, {data, len});
      return 0;
    }
    s->consume(sid, len);
    if (s->tunnel) {
      s->on_rx_data({data, len});
    }
    return 0;
  }

  static int h3_deferred_consume(nghttp3_conn*, std::int64_t sid, std::size_t n, void* u, void*) {
    of(u)->consume(sid, n);
    return 0;
  }

  static int h3_recv_header(nghttp3_conn*, std::int64_t sid, std::int32_t token, nghttp3_rcbuf* name,
                            nghttp3_rcbuf* value, std::uint8_t, void* u, void*) {
    auto* s = of(u);
    auto v = rcbuf_view(value);
    if (s->is_server) {
      if (sid == s->stream_id || s->tcp.contains(sid)) {
        return 0;  // trailers
      }
      auto& r = s->heads[sid];
      switch (token) {
        case NGHTTP3_QPACK_TOKEN__METHOD:
          r.method = v;
          break;
        case NGHTTP3_QPACK_TOKEN__PROTOCOL:
          r.protocol = v;
          break;
        case NGHTTP3_QPACK_TOKEN__SCHEME:
          r.scheme = v;
          break;
        case NGHTTP3_QPACK_TOKEN__AUTHORITY:
          r.authority = v;
          break;
        case NGHTTP3_QPACK_TOKEN__PATH:
          r.path = v;
          break;
        default:
          if (rcbuf_view(name) == session_header) {
            r.session = v;
          }
      }
    } else if ((sid == s->stream_id || s->tcp.contains(sid)) && token == NGHTTP3_QPACK_TOKEN__STATUS) {
      int st = 0;
      for (char ch : v) {
        if (ch < '0' || ch > '9') {
          st = 0;
          break;
        }
        st = st * 10 + (ch - '0');
      }
      if (sid == s->stream_id) {
        s->status = st;
      } else {
        s->tcp[sid].status = st;
      }
    }
    return 0;
  }

  static int h3_end_headers(nghttp3_conn*, std::int64_t sid, int, void* u, void*) {
    of(u)->on_headers_done(sid);
    return 0;
  }

  static int h3_end_stream(nghttp3_conn*, std::int64_t sid, void* u, void*) {
    auto* s = of(u);
    if (auto it = s->tcp.find(sid); it != s->tcp.end() && !it->second.refused) {
      s->events.emplace_back(StreamEvent::Kind::fin, sid);
    }
    return 0;
  }

  static int h3_stop_sending(nghttp3_conn*, std::int64_t sid, std::uint64_t code, void* u, void*) {
    auto* s = of(u);
    if (ngtcp2_conn_shutdown_stream_read(s->conn, 0, sid, code) != 0) {
      return NGHTTP3_ERR_CALLBACK_FAILURE;
    }
    return 0;
  }

  static int h3_reset_stream(nghttp3_conn*, std::int64_t sid, std::uint64_t code, void* u, void*) {
    auto* s = of(u);
    if (ngtcp2_conn_shutdown_stream_write(s->conn, 0, sid, code) != 0) {
      return NGHTTP3_ERR_CALLBACK_FAILURE;
    }
    return 0;
  }

  static nghttp3_ssize h3_read_data(nghttp3_conn*, std::int64_t sid, nghttp3_vec* vec, std::size_t veccnt,
                                    std::uint32_t* pflags, void* u, void*) {
    auto* s = of(u);
    if (sid != s->stream_id) {
      return s->read_tcp(sid, vec, veccnt, pflags);
    }
    return s->read_body(vec, veccnt, pflags);
  }

  static void h3_rand(std::uint8_t* dest, std::size_t len) { crypto::random_bytes({dest, len}); }

  ngtcp2_callbacks quic_callbacks() const {
    ngtcp2_callbacks c{};
    if (is_server) {
      c.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
    } else {
      c.client_initial = ngtcp2_crypto_client_initial_cb;
      c.recv_retry = ngtcp2_crypto_recv_retry_cb;
    }
    c.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
    c.handshake_completed = cb_handshake_completed;
    c.encrypt = ngtcp2_crypto_encrypt_cb;
    c.decrypt = ngtcp2_crypto_decrypt_cb;
    c.hp_mask = ngtcp2_crypto_hp_mask_cb;
    c.recv_stream_data = cb_recv_stream_data;
    c.acked_stream_data_offset = cb_acked_stream_data_offset;
    c.stream_close = cb_stream_close;
    c.rand = rand_cb;
    c.remove_connection_id = cb_remove_connection_id;
    c.update_key = ngtcp2_crypto_update_key_cb;
    c.stream_reset = cb_stream_reset;
    c.extend_max_remote_streams_bidi = cb_extend_max_remote_streams_bidi;
    c.extend_max_stream_data = cb_extend_max_stream_data;
    c.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
    c.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
    c.recv_datagram = cb_recv_datagram;
    c.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
    c.get_new_connection_id2 = cb_get_new_connection_id;
    c.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
    return c;
  }

  void fill_params(ngtcp2_transport_params& p, std::chrono::seconds idle) const {
    ngtcp2_transport_params_default(&p);
    // The client receives the downloads: large windows keep a long lossy path full (bytes are taken as
    // soon as lwIP accepts them). The server receives uploads and keeps 1 MiB per stream.
    p.initial_max_stream_data_bidi_local = is_server ? 1 << 20 : 8 << 20;
    p.initial_max_stream_data_bidi_remote = 1 << 20;
    p.initial_max_stream_data_uni = 1 << 16;
    p.initial_max_data = is_server ? 16 << 20 : 32 << 20;
    p.initial_max_streams_bidi = is_server ? server_max_streams : 0;
    p.initial_max_streams_uni = 3;
    p.max_idle_timeout = static_cast<ngtcp2_duration>(idle.count()) * NGTCP2_SECONDS;
    p.max_datagram_frame_size = max_datagram_frame;
    p.active_connection_id_limit = 4;
  }

  void fill_settings(ngtcp2_settings& s) const {
    ngtcp2_settings_default(&s);
    s.initial_ts = timestamp();
    s.max_tx_udp_payload_size = max_udp_payload;
    s.no_tx_udp_payload_size_shaping = 1;
    s.no_pmtud = 1;
    s.cc_algo = NGTCP2_CC_ALGO_BBR;
  }
};

}
