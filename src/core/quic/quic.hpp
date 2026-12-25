#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/io/address.hpp"
#include "core/wire/capsule.hpp"
#include "core/base/errc.hpp"
#include "core/io/loop.hpp"
#include "core/tunnel/tunnel.hpp"

namespace roommate::core::quic {

inline constexpr std::string_view alpn = "h3";
inline constexpr std::string_view connect_ip_protocol = "connect-ip";
inline constexpr std::string_view connect_ip_path = "/.well-known/masque/ip/*/*/";
inline constexpr std::string_view session_header = "roommate-session";

class TlsContext {
public:
  static Result<std::shared_ptr<TlsContext>> server(const std::string& cert_file, const std::string& key_file);
  static Result<std::shared_ptr<TlsContext>> client(const std::string& ca_file, const std::string& pin = {});
  ~TlsContext();
  TlsContext(const TlsContext&) = delete;
  TlsContext& operator=(const TlsContext&) = delete;

  void* native() const noexcept { return ctx_; }

private:
  explicit TlsContext(void* ctx) : ctx_(ctx) {}
  void* ctx_;
};

struct QuicRequest {
  std::string method;
  std::string protocol;
  std::string scheme;
  std::string authority;
  std::string path;
  std::string session;
};

struct ConnCallbacks {
  std::function<void(std::span<const std::uint8_t>, const Address&)> send;
  std::function<void()> on_ready;
  std::function<bool(const QuicRequest&)> on_request;
  std::function<void(int)> on_response;
  std::function<void(capsule::View)> on_capsule;
  std::function<void(std::span<const std::uint8_t>)> on_datagram;
  std::function<void(const std::string&)> on_cid_new;
  std::function<void(const std::string&)> on_cid_retired;
  std::function<void(Errc)> on_closed;

  // TCP streams beside the tunnel: plain CONNECT a.b.c.d:port, one bidirectional stream each.
  // Server: on_connect, then accept or refuse. Client: open, then on_connect_response.
  // Received bytes count against the windows until stream_consumed().
  std::function<void(std::int64_t, std::string_view)> on_connect;
  std::function<void(std::int64_t, int)> on_connect_response;
  std::function<void(std::int64_t, std::span<const std::uint8_t>)> on_stream_data;
  std::function<void(std::int64_t)> on_stream_fin;
  std::function<void(std::int64_t)> on_stream_closed;
  std::function<void(std::int64_t)> on_stream_writable;
};

struct ConnStats {
  std::uint64_t datagrams_sent = 0;
  std::uint64_t datagrams_received = 0;
  std::uint64_t datagrams_dropped = 0;
  std::uint64_t packets_sent = 0;
  std::uint64_t packets_received = 0;
};

struct Initial {
  std::string dcid;
  std::vector<std::uint8_t> token;
};

Result<std::string> packet_dcid(std::span<const std::uint8_t> pkt);
Result<Initial> parse_initial(std::span<const std::uint8_t> pkt);

class Conn {
public:
  struct ClientConfig {
    std::string sni;
    std::vector<std::uint8_t> token;
    Address local;
    Address remote;
    std::chrono::seconds idle_timeout{30};
    std::chrono::milliseconds keep_alive{2000};
  };

  struct ServerConfig {
    Address local;
    Address remote;
    std::span<const std::uint8_t> initial_packet;
    std::span<const std::uint8_t> static_secret;
    std::chrono::seconds idle_timeout{30};
    std::chrono::milliseconds keep_alive{2000};
  };

  static Result<std::unique_ptr<Conn>> client(Loop& loop, std::shared_ptr<TlsContext> tls, ClientConfig cfg,
                                              ConnCallbacks cb);
  static Result<std::unique_ptr<Conn>> server(Loop& loop, std::shared_ptr<TlsContext> tls, ServerConfig cfg,
                                              ConnCallbacks cb);
  ~Conn();
  Conn(const Conn&) = delete;
  Conn& operator=(const Conn&) = delete;

  void on_packet(std::span<const std::uint8_t> pkt, const Address& remote);
  Status submit_connect_ip(QuicRequest req);
  void send_capsules(std::span<const std::uint8_t> capsules);
  bool send_datagram(std::span<const std::uint8_t> packet);
  void close();

  Result<std::int64_t> open_stream(std::string_view authority);
  void accept(std::int64_t id);
  void refuse(std::int64_t id, int status);
  // Always takes the bytes; false asks the caller to stop reading until on_stream_writable.
  bool stream_write(std::int64_t id, std::span<const std::uint8_t> data);
  void stream_finish(std::int64_t id);
  void stream_reset(std::int64_t id);
  void stream_consumed(std::int64_t id, std::size_t n);
  std::size_t streams() const noexcept;

  bool closed() const noexcept;
  bool tunnel_open() const noexcept;
  std::vector<std::string> cids() const;
  const ConnStats& stats() const noexcept;

  struct Impl;

private:
  explicit Conn(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

class QuicPipe final : public Pipe {
public:
  explicit QuicPipe(Conn& conn) : conn_(conn) {}
  void send_control(std::span<const std::uint8_t> capsules) override { conn_.send_capsules(capsules); }
  bool send_packet(std::span<const std::uint8_t> packet, std::size_t) override { return conn_.send_datagram(packet); }

private:
  Conn& conn_;
};

}
