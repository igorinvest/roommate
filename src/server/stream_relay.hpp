#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string_view>

#include "core/h2/h2.hpp"
#include "core/io/loop.hpp"
#include "core/quic/quic.hpp"
#include "server/policy/destination.hpp"

namespace roommate::server {

class Shard;
struct Session;

// The connection that carries the streams: HTTP/2 inside REALITY or HTTP/3 over QUIC.
class StreamPort {
public:
  virtual ~StreamPort() = default;
  virtual void accept(std::int64_t id) = 0;
  virtual void refuse(std::int64_t id, int status) = 0;
  virtual bool write(std::int64_t id, std::span<const std::uint8_t> data) = 0;
  virtual void finish(std::int64_t id) = 0;
  virtual void reset(std::int64_t id) = 0;
  virtual void consumed(std::int64_t id, std::size_t n) = 0;
};

class H2Port final : public StreamPort {
public:
  explicit H2Port(core::h2::Http2Session& s) : s_(s) {}
  void accept(std::int64_t id) override { s_.accept(static_cast<std::int32_t>(id)); }
  void refuse(std::int64_t id, int status) override { s_.refuse(static_cast<std::int32_t>(id), status); }
  bool write(std::int64_t id, std::span<const std::uint8_t> d) override { return s_.write(static_cast<std::int32_t>(id), d); }
  void finish(std::int64_t id) override { s_.finish(static_cast<std::int32_t>(id)); }
  void reset(std::int64_t id) override { s_.reset(static_cast<std::int32_t>(id)); }
  void consumed(std::int64_t id, std::size_t n) override { s_.consumed(static_cast<std::int32_t>(id), n); }

private:
  core::h2::Http2Session& s_;
};

class QuicPort final : public StreamPort {
public:
  explicit QuicPort(core::quic::Conn& c) : c_(c) {}
  void accept(std::int64_t id) override { c_.accept(id); }
  void refuse(std::int64_t id, int status) override { c_.refuse(id, status); }
  bool write(std::int64_t id, std::span<const std::uint8_t> d) override { return c_.stream_write(id, d); }
  void finish(std::int64_t id) override { c_.stream_finish(id); }
  void reset(std::int64_t id) override { c_.stream_reset(id); }
  void consumed(std::int64_t id, std::size_t n) override { c_.stream_consumed(id, n); }

private:
  core::quic::Conn& c_;
};

// The server end of TCP streams on one connection (REALITY or QUIC): one socket per CONNECT host:port stream.
// Bytes from a socket go to the stream; bytes from the stream are written to the socket and only then
// acknowledged (consumed), so a slow destination slows its own stream, not the connection.
class StreamRelay {
public:
  // session() names the logged-in session the streams belong to, or null before login.
  StreamRelay(Shard& shard, std::function<Session*()> session);
  ~StreamRelay();
  StreamRelay(const StreamRelay&) = delete;
  StreamRelay& operator=(const StreamRelay&) = delete;

  void bind(std::unique_ptr<StreamPort> port) { port_ = std::move(port); }
  void on_connect(std::int64_t id, std::string_view authority);
  void on_data(std::int64_t id, std::span<const std::uint8_t> data);
  void on_fin(std::int64_t id);
  void on_closed(std::int64_t id);
  void on_writable(std::int64_t id);
  void close_all();
  std::size_t open() const noexcept { return tcps_.size(); }

  struct Tcp;

private:
  void refuse(std::int64_t id, StreamRefusal why);
  void close(std::int64_t id);
  void on_connected(std::int64_t id, int status);
  void on_read(std::int64_t id, std::span<const std::uint8_t> data);
  void on_end(std::int64_t id, int status);
  void to_socket(std::int64_t id, std::span<const std::uint8_t> data);
  void on_timer();
  bool take_token();

  Shard& shard_;
  std::function<Session*()> session_;
  std::unique_ptr<StreamPort> port_;
  std::map<std::int64_t, std::unique_ptr<Tcp>> tcps_;
  core::Timer timer_;
  double tokens_ = 0;
  std::chrono::milliseconds refilled_{0};
  std::array<char, 65536> rbuf_{};
};

}
