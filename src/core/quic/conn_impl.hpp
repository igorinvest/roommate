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

#include "core/base/lifetime.hpp"
#include "core/io/stream_window.hpp"

namespace roommate::core::quic {

inline constexpr std::size_t scid_len = 18;
inline constexpr std::size_t max_udp_payload = 1452;
inline constexpr std::size_t datagram_queue_limit = 256;
inline constexpr std::uint64_t max_datagram_frame = 65535;
// TCP streams: per-stream and per-connection limits on bytes queued but not yet handed to QUIC. Bytes on
// the way are limited by the congestion window and by what the peer allows, not by these.
inline constexpr std::size_t stream_queued_limit = 256 * 1024;
inline constexpr std::size_t streams_queued_limit = 8 * 1024 * 1024;
inline constexpr std::size_t least_queued = 16 * 1024;  // however full the connection is
inline constexpr ReceiveLimits receive_limits{};
inline constexpr std::uint64_t server_max_streams = 300;

struct QuicStream {
  bool open = false;
  bool refused = false;
  int status = 0;
  std::deque<std::vector<std::uint8_t>> tx;
  std::size_t tx_unsent = 0;
  std::size_t tx_front_acked = 0;
  std::size_t tx_bytes = 0;  // of the unsent chunks
  bool fin_queued = false;
  bool blocked = false;
  ReceiveWindow window{receive_limits.least, std::chrono::steady_clock::now()};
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

inline std::string cid_key(const ngtcp2_cid& cid) {
  return std::string(reinterpret_cast<const char*>(cid.data), cid.datalen);
}

inline ngtcp2_addr as_addr(const Address& a) noexcept { return ngtcp2_addr{const_cast<sockaddr*>(a.get()), a.len}; }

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
    lifetime.end();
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
  StreamHandlers handlers;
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
  ConnectionWindow unread;
  // What the TCP streams hold, without `id`.
  std::size_t held(std::int64_t id, std::chrono::steady_clock::time_point now) const {
    std::size_t sum = 0;
    for (const auto& [other, st] : tcp) {
      sum += other == id ? 0 : st.window.held(now);
    }
    return sum;
  }
  void add_tcp(std::int64_t id) {
    const auto more = tcp[id].window.open(receive_limits, held(id, std::chrono::steady_clock::now()));
    ngtcp2_conn_extend_max_stream_offset(conn, id, more);
  }
  // How much a TCP stream may queue: streams whose peer takes nothing must not use up all of it.
  std::size_t queue_limit(const QuicStream& st) const {
    return fair_share(streams_queued_limit, tcp_queued - st.tx_bytes, least_queued, stream_queued_limit);
  }
  bool delivering = false;

  std::vector<std::string> cids;
  std::array<std::uint8_t, 32> static_secret{};
  bool closed = false;
  bool notified = false;
  bool in_read = false;
  std::optional<std::uint64_t> pending_close;
  Lifetime lifetime;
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

  void on_tcp_data(std::int64_t sid, std::span<const std::uint8_t> data);
  void on_tcp_acked(std::int64_t sid, std::uint64_t n);
  void on_tcp_closed(std::int64_t sid);
  nghttp3_ssize read_tcp(std::int64_t sid, nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags);
  void reject_stream(std::int64_t sid, std::uint64_t code);
  // Hands recorded stream events to the owner. False when the owner destroyed the connection.
  bool deliver();

  // What QUIC reports (callbacks.cpp). False: the connection cannot go on.
  bool on_handshake_done();
  bool on_stream_bytes(std::int64_t sid, std::span<const std::uint8_t> data, bool fin);
  bool on_stream_acked(std::int64_t sid, std::uint64_t n);
  bool on_stream_closed(std::int64_t sid, std::uint64_t code);
  bool on_stream_reset(std::int64_t sid);
  bool on_stream_room(std::int64_t sid);
  void on_max_streams(std::uint64_t max);
  bool new_cid(ngtcp2_cid& cid, ngtcp2_stateless_reset_token& token, std::size_t len);
  void retire_cid(const ngtcp2_cid& cid);
  void on_dgram(std::span<const std::uint8_t> data);

  // What HTTP/3 reports and asks for, on the tunnel's stream and on the TCP streams.
  void on_header(std::int64_t sid, std::int32_t token, std::string_view name, std::string_view value);
  void on_headers_done(std::int64_t sid);
  void on_h3_data(std::int64_t sid, std::span<const std::uint8_t> data);
  void on_h3_acked(std::int64_t sid, std::uint64_t n);
  void on_h3_end(std::int64_t sid);
  bool stop_reading(std::int64_t sid, std::uint64_t code);
  bool stop_writing(std::int64_t sid, std::uint64_t code);
  nghttp3_ssize read(std::int64_t sid, nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags);
};

}
