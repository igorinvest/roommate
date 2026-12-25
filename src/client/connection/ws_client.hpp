#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <uv.h>

#include "client/close_reason.hpp"
#include "core/base/errc.hpp"
#include "core/io/loop.hpp"
#include "core/wire/capsule.hpp"
#include "core/base/net.hpp"
#include "core/reality/reality.hpp"
#include "core/io/tcp.hpp"

typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;
typedef struct bio_st BIO;

namespace roommate::core::h2 {
class Http2Session;
}

namespace roommate::client {

struct RealityTarget {
  core::reality::Key server_pub{};
  core::reality::ShortId short_id{};
  std::uint64_t control_type = core::capsule::default_control_type;
};

struct WsTarget {
  std::string host;
  std::string sni;
  std::string path = "/tunnel";
  std::uint16_t port = 443;
  std::string ca_file;
  std::string pin;  // accept only the certificate with this fingerprint (core/base/pin.hpp)
  bool tls = true;
  std::optional<RealityTarget> reality;
};

class WsClient {
public:
  struct Callbacks {
    std::function<void()> on_open;
    std::function<void(std::string_view)> on_text;
    std::function<void(std::span<const std::uint8_t>)> on_binary;
    std::function<void(WsClose, int)> on_close;
  };

  // TCP streams (HTTP/2 CONNECT host:port) over REALITY or WS. Data must be acknowledged with
  // stream_consumed() once it has been taken; that opens the server's window again.
  struct StreamCallbacks {
    std::function<void(std::int32_t, int)> on_response;
    std::function<void(std::int32_t, std::span<const std::uint8_t>)> on_data;
    std::function<void(std::int32_t)> on_fin;
    std::function<void(std::int32_t)> on_closed;
    std::function<void(std::int32_t)> on_writable;
  };

  WsClient(core::Loop& loop, WsTarget target, Callbacks cb, std::function<void(int fd)> protect = nullptr);
  ~WsClient();
  WsClient(const WsClient&) = delete;
  WsClient& operator=(const WsClient&) = delete;

  core::Status connect(core::Ipv4 addr);
  bool send_text(std::string_view text);
  bool send_binary(std::span<const std::uint8_t> data);
  void close(std::uint16_t code = 1000);
  std::size_t buffered() const noexcept { return pending_write_bytes_; }

  void set_stream_callbacks(StreamCallbacks cb) { scb_ = std::move(cb); }
  // Stream shaping, used by the HTTP/2 session of the next connection.
  void set_stream_padding(std::function<std::size_t(std::size_t, std::size_t)> f, std::uint64_t padding_type) {
    stream_padding_ = std::move(f);
    padding_type_ = padding_type;
  }
  core::Result<std::int32_t> open_stream(std::string_view authority);
  bool stream_write(std::int32_t id, std::span<const std::uint8_t> data);
  void stream_finish(std::int32_t id);
  void stream_reset(std::int32_t id);
  void stream_consumed(std::int32_t id, std::size_t n);
  bool open() const noexcept { return state_ == State::open; }

  static constexpr std::size_t max_message = 1024 * 1024 + 4096;
  static constexpr std::size_t max_buffered = 4 * 1024 * 1024;
  // HTTP/2 output goes out as WS binary messages of at most this size.
  static constexpr std::size_t message_chunk = 64 * 1024;

private:
  enum class State : std::uint8_t { idle, connecting, tls, upgrading, open, closing, closed };

  void on_connected(int status);

  void handle_bytes(std::span<const std::uint8_t> in);
  void drive_tls();
  void flush_tls();
  void write_raw(std::span<const std::uint8_t> bytes);
  void write_plain(std::span<const std::uint8_t> bytes);
  void send_upgrade();
  void handle_plain(std::span<const std::uint8_t> in);
  bool parse_upgrade();
  void parse_frames();
  bool send_frame(std::uint8_t opcode, std::span<const std::uint8_t> payload);
  void fail(WsClose why, int detail = 0);
  bool setup_reality();
  // REALITY (inside TLS) and WS (inside binary messages) carry the same HTTP/2 session: the
  // connect-ip request whose body holds the capsules, and CONNECT streams for TCP.
  void start_h2();
  void h2_output(std::span<const std::uint8_t> out);
  void h2_input(std::span<const std::uint8_t> in);
  void on_body(std::span<const std::uint8_t> body);
  void ws_message(std::uint8_t opcode, std::span<const std::uint8_t> payload);
  // A write has completed: the HTTP/2 session may send more.
  void drained();
  std::uint64_t control_type() const noexcept;
  static int on_session_id(SSL* ssl, const std::uint8_t* priv, const std::uint8_t* pub, std::uint8_t* sid,
                           std::size_t len, void* arg);
  void teardown();

  core::Loop& loop_;
  WsTarget target_;
  Callbacks cb_;
  StreamCallbacks scb_;
  std::function<std::size_t(std::size_t, std::size_t)> stream_padding_;
  std::uint64_t padding_type_ = 0x2b7e5ad1;
  std::function<void(int)> protect_;
  State state_ = State::idle;
  std::unique_ptr<core::TcpStream> tcp_;
  SSL_CTX* ctx_ = nullptr;
  SSL* ssl_ = nullptr;
  BIO* rbio_ = nullptr;
  BIO* wbio_ = nullptr;
  std::string key_;
  std::vector<std::uint8_t> in_;
  std::vector<std::uint8_t> message_;
  std::uint8_t message_opcode_ = 0;
  std::size_t pending_write_bytes_ = 0;
  std::shared_ptr<bool> alive_;
  std::optional<core::reality::Secrets> secrets_;
  std::shared_ptr<core::capsule::StreamReader> reader_;
  std::unique_ptr<core::h2::Http2Session> h2_;
  std::array<char, 65536> read_buf_{};
};

}
