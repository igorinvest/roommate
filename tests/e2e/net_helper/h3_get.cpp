#include "net_helper.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <memory>

#include <nghttp3/nghttp3.h>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_boringssl.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <poll.h>

namespace net_helper {

namespace {

ngtcp2_tstamp now() {
  return static_cast<ngtcp2_tstamp>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

void check(int rv, const char* what) {
  if (rv != 0) {
    throw std::runtime_error(std::string(what) + ": " + ngtcp2_strerror(rv));
  }
}

// One download over HTTP/3, with the QUIC libraries directly. The server's certificate is not checked.
class Download {
public:
  Download(const std::string& ip, std::uint16_t port, std::string path);
  Download(const Download&) = delete;
  Download& operator=(const Download&) = delete;
  ~Download() {
    nghttp3_conn_del(h3_);
    ngtcp2_conn_del(conn_);
    SSL_free(ssl_);
    SSL_CTX_free(tls_);
  }

  void run(int timeout_s);
  int report();

private:
  static Download& of(void* user) { return *static_cast<Download*>(user); }
  ngtcp2_callbacks quic_callbacks() const;
  void start_h3();
  void write();
  void read_packets();
  void take(std::int64_t stream, std::size_t n) {
    ngtcp2_conn_extend_max_stream_offset(conn_, stream, n);
    ngtcp2_conn_extend_max_offset(conn_, n);
  }

  Socket socket_;
  sockaddr_in local_{};
  sockaddr_in remote_;
  std::string host_;
  std::string path_;
  SSL_CTX* tls_ = nullptr;
  SSL* ssl_ = nullptr;
  ngtcp2_crypto_conn_ref ref_{};
  ngtcp2_conn* conn_ = nullptr;
  nghttp3_conn* h3_ = nullptr;

  std::chrono::steady_clock::time_point asked_;
  std::chrono::duration<double> took_{};
  std::string status_ = "-";
  std::size_t bytes_ = 0;
  Sha256 sha_;
  bool complete_ = false;
  bool closed_ = false;
};

Download::Download(const std::string& ip, std::uint16_t port, std::string path)
    : socket_(udp_socket()), remote_(address(ip, port)), host_(ip), path_(std::move(path)) {
  const int buffer = 4 << 20;
  setsockopt(socket_.fd(), SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
  socklen_t len = sizeof(local_);
  if (connect(socket_.fd(), reinterpret_cast<const sockaddr*>(&remote_), sizeof(remote_)) != 0 ||
      getsockname(socket_.fd(), reinterpret_cast<sockaddr*>(&local_), &len) != 0) {
    throw std::runtime_error("no way to the server");
  }

  tls_ = SSL_CTX_new(TLS_client_method());
  check(ngtcp2_crypto_boringssl_configure_client_context(tls_), "TLS");
  ssl_ = SSL_new(tls_);
  ref_.user_data = this;
  ref_.get_conn = [](ngtcp2_crypto_conn_ref* r) { return of(r->user_data).conn_; };
  SSL_set_app_data(ssl_, &ref_);
  SSL_set_connect_state(ssl_);
  const std::array<std::uint8_t, 3> alpn = {2, 'h', '3'};
  SSL_set_alpn_protos(ssl_, alpn.data(), alpn.size());

  ngtcp2_settings settings;
  ngtcp2_settings_default(&settings);
  settings.initial_ts = now();
  ngtcp2_transport_params params;
  ngtcp2_transport_params_default(&params);
  params.initial_max_data = 64 << 20;
  params.initial_max_stream_data_bidi_local = 32 << 20;
  params.initial_max_stream_data_uni = 1 << 20;
  params.initial_max_streams_uni = 3;
  params.max_idle_timeout = 60 * NGTCP2_SECONDS;

  ngtcp2_cid to, from;
  to.datalen = from.datalen = 16;
  RAND_bytes(to.data, to.datalen);
  RAND_bytes(from.data, from.datalen);
  const ngtcp2_path way{{reinterpret_cast<sockaddr*>(&local_), sizeof(local_)},
                        {reinterpret_cast<sockaddr*>(&remote_), sizeof(remote_)},
                        nullptr};
  const auto callbacks = quic_callbacks();
  check(ngtcp2_conn_client_new(&conn_, &to, &from, &way, NGTCP2_PROTO_VER_V1, &callbacks, &settings, &params, nullptr,
                               this),
        "QUIC");
  ngtcp2_conn_set_tls_native_handle(conn_, ssl_);
}

ngtcp2_callbacks Download::quic_callbacks() const {
  ngtcp2_callbacks c{};
  c.client_initial = ngtcp2_crypto_client_initial_cb;
  c.recv_retry = ngtcp2_crypto_recv_retry_cb;
  c.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
  c.encrypt = ngtcp2_crypto_encrypt_cb;
  c.decrypt = ngtcp2_crypto_decrypt_cb;
  c.hp_mask = ngtcp2_crypto_hp_mask_cb;
  c.update_key = ngtcp2_crypto_update_key_cb;
  c.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
  c.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
  c.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
  c.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
  c.rand = [](std::uint8_t* out, std::size_t n, const ngtcp2_rand_ctx*) { RAND_bytes(out, n); };
  c.get_new_connection_id2 = [](ngtcp2_conn*, ngtcp2_cid* cid, ngtcp2_stateless_reset_token* token, std::size_t n,
                                void*) {
    RAND_bytes(cid->data, n);
    cid->datalen = n;
    RAND_bytes(token->data, sizeof(token->data));
    return 0;
  };
  c.handshake_completed = [](ngtcp2_conn*, void* u) {
    try {
      of(u).start_h3();
      return 0;
    } catch (const std::exception&) {
      return static_cast<int>(NGTCP2_ERR_CALLBACK_FAILURE);
    }
  };
  c.recv_stream_data = [](ngtcp2_conn* conn, std::uint32_t flags, std::int64_t stream, std::uint64_t,
                          const std::uint8_t* data, std::size_t n, void* u, void*) {
    const auto used = nghttp3_conn_read_stream2(of(u).h3_, stream, data, n, (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0,
                                                ngtcp2_conn_get_timestamp(conn));
    if (used < 0) {
      return static_cast<int>(NGTCP2_ERR_CALLBACK_FAILURE);
    }
    of(u).take(stream, static_cast<std::size_t>(used));
    return 0;
  };
  c.acked_stream_data_offset = [](ngtcp2_conn*, std::int64_t stream, std::uint64_t, std::uint64_t n, void* u, void*) {
    return nghttp3_conn_add_ack_offset(of(u).h3_, stream, n) == 0 ? 0 : static_cast<int>(NGTCP2_ERR_CALLBACK_FAILURE);
  };
  c.extend_max_stream_data = [](ngtcp2_conn*, std::int64_t stream, std::uint64_t, void* u, void*) {
    return nghttp3_conn_unblock_stream(of(u).h3_, stream) == 0 ? 0 : static_cast<int>(NGTCP2_ERR_CALLBACK_FAILURE);
  };
  return c;
}

void Download::start_h3() {
  nghttp3_callbacks c{};
  c.recv_header = [](nghttp3_conn*, std::int64_t, std::int32_t token, nghttp3_rcbuf*, nghttp3_rcbuf* value,
                     std::uint8_t, void* u, void*) {
    if (token == NGHTTP3_QPACK_TOKEN__STATUS) {
      const auto v = nghttp3_rcbuf_get_buf(value);
      of(u).status_.assign(reinterpret_cast<const char*>(v.base), v.len);
    }
    return 0;
  };
  c.recv_data = [](nghttp3_conn*, std::int64_t stream, const std::uint8_t* data, std::size_t n, void* u, void*) {
    of(u).sha_.add({data, n});
    of(u).bytes_ += n;
    of(u).take(stream, n);
    return 0;
  };
  c.deferred_consume = [](nghttp3_conn*, std::int64_t stream, std::size_t n, void* u, void*) {
    of(u).take(stream, n);
    return 0;
  };
  c.end_stream = [](nghttp3_conn*, std::int64_t, void* u, void*) {
    of(u).complete_ = true;
    return 0;
  };
  c.rand = [](std::uint8_t* out, std::size_t n) { RAND_bytes(out, n); };
  nghttp3_settings settings;
  nghttp3_settings_default(&settings);
  check(nghttp3_conn_client_new(&h3_, &c, &settings, nghttp3_mem_default(), this), "HTTP/3");

  std::int64_t control = 0, encoder = 0, decoder = 0, request = 0;
  check(ngtcp2_conn_open_uni_stream(conn_, &control, nullptr), "control stream");
  check(ngtcp2_conn_open_uni_stream(conn_, &encoder, nullptr), "encoder stream");
  check(ngtcp2_conn_open_uni_stream(conn_, &decoder, nullptr), "decoder stream");
  check(nghttp3_conn_bind_control_stream(h3_, control), "control stream");
  check(nghttp3_conn_bind_qpack_streams(h3_, encoder, decoder), "header streams");
  check(ngtcp2_conn_open_bidi_stream(conn_, &request, nullptr), "request stream");
  const auto header = [](std::string_view name, std::string_view value) {
    return nghttp3_nv{reinterpret_cast<std::uint8_t*>(const_cast<char*>(name.data())),
                      reinterpret_cast<std::uint8_t*>(const_cast<char*>(value.data())), name.size(), value.size(),
                      NGHTTP3_NV_FLAG_NONE};
  };
  const std::array headers = {header(":method", "GET"), header(":scheme", "https"), header(":authority", host_),
                              header(":path", path_)};
  check(nghttp3_conn_submit_request(h3_, request, headers.data(), headers.size(), nullptr, nullptr), "request");
  asked_ = std::chrono::steady_clock::now();
}

void Download::write() {
  std::array<std::uint8_t, 1452> packet;
  ngtcp2_path_storage way;
  ngtcp2_path_storage_zero(&way);
  ngtcp2_pkt_info info{};
  const auto ts = now();
  for (;;) {
    std::int64_t stream = -1;
    int fin = 0;
    std::array<nghttp3_vec, 16> parts{};
    nghttp3_ssize count = 0;
    if (h3_ != nullptr) {
      count = nghttp3_conn_writev_stream(h3_, &stream, &fin, parts.data(), parts.size());
      if (count < 0) {
        throw std::runtime_error(nghttp3_strerror(static_cast<int>(count)));
      }
    }
    ngtcp2_ssize taken = -1;
    const std::uint32_t flags =
        NGTCP2_WRITE_STREAM_FLAG_MORE | (fin != 0 ? NGTCP2_WRITE_STREAM_FLAG_FIN : NGTCP2_WRITE_STREAM_FLAG_NONE);
    const auto n = ngtcp2_conn_writev_stream(conn_, &way.path, &info, packet.data(), packet.size(), &taken, flags,
                                             stream, reinterpret_cast<const ngtcp2_vec*>(parts.data()),
                                             static_cast<std::size_t>(count), ts);
    if (n == NGTCP2_ERR_STREAM_DATA_BLOCKED) {
      nghttp3_conn_block_stream(h3_, stream);
      continue;
    }
    if (n == NGTCP2_ERR_STREAM_SHUT_WR) {
      nghttp3_conn_shutdown_stream_write(h3_, stream);
      continue;
    }
    if (taken >= 0) {
      check(nghttp3_conn_add_write_offset(h3_, stream, static_cast<std::uint64_t>(taken)), "write");
    }
    if (n == NGTCP2_ERR_WRITE_MORE) {
      continue;
    }
    if (n < 0) {
      check(static_cast<int>(n), "write");
    }
    if (n == 0) {
      break;
    }
    send(socket_.fd(), packet.data(), static_cast<std::size_t>(n), 0);
  }
  ngtcp2_conn_update_pkt_tx_time(conn_, ts);
}

void Download::read_packets() {
  std::array<std::uint8_t, 65535> packet;
  // A few at a time, so that the answers to them are not kept waiting.
  for (int i = 0; i < 16; ++i) {
    const auto n = recv(socket_.fd(), packet.data(), packet.size(), MSG_DONTWAIT);
    if (n < 0) {
      return;
    }
    const ngtcp2_path way{{reinterpret_cast<sockaddr*>(&local_), sizeof(local_)},
                          {reinterpret_cast<sockaddr*>(&remote_), sizeof(remote_)},
                          nullptr};
    const ngtcp2_pkt_info info{};
    const int rv = ngtcp2_conn_read_pkt(conn_, &way, &info, packet.data(), static_cast<std::size_t>(n), now());
    if (rv == NGTCP2_ERR_DRAINING) {
      closed_ = true;
      return;
    }
    check(rv, "read");
  }
}

void Download::run(int timeout_s) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
  write();
  while (!complete_) {
    if (closed_) {
      throw std::runtime_error("the server closed the connection");
    }
    if (std::chrono::steady_clock::now() > end) {
      throw std::runtime_error("not finished in time, " + std::to_string(bytes_) + " bytes so far");
    }
    const auto expiry = ngtcp2_conn_get_expiry(conn_);
    const auto ts = now();
    const auto wait_ms = expiry <= ts ? 0 : std::min<std::uint64_t>((expiry - ts + 999999) / 1000000, 100);
    pollfd p{socket_.fd(), POLLIN, 0};
    if (poll(&p, 1, static_cast<int>(wait_ms)) > 0) {
      read_packets();
    }
    if (ngtcp2_conn_get_expiry(conn_) <= now()) {
      check(ngtcp2_conn_handle_expiry(conn_, now()), "timer");
    }
    if (!closed_) {
      write();
    }
  }
  took_ = std::chrono::steady_clock::now() - asked_;

  // Say goodbye, so that the server does not keep the connection.
  std::array<std::uint8_t, 1452> packet;
  ngtcp2_ccerr reason;
  ngtcp2_ccerr_set_application_error(&reason, NGHTTP3_H3_NO_ERROR, nullptr, 0);
  ngtcp2_pkt_info info{};
  const auto n =
      ngtcp2_conn_write_connection_close(conn_, nullptr, &info, packet.data(), packet.size(), &reason, now());
  if (n > 0) {
    send(socket_.fd(), packet.data(), static_cast<std::size_t>(n), 0);
  }
}

int Download::report() {
  std::printf("status=%s bytes=%zu seconds=%.2f bytes_per_s=%.0f sha256=%s\n", status_.c_str(), bytes_, took_.count(),
              static_cast<double>(bytes_) / took_.count(), sha_.hex().c_str());
  return status_ == "200" ? 0 : 1;
}

}

int h3_get(const std::string& ip, std::uint16_t port, const std::string& path, int timeout_s) {
  Download d(ip, port, path);
  d.run(timeout_s);
  return d.report();
}

}
