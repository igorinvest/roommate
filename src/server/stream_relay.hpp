#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string_view>

#include "core/io/loop.hpp"
#include "core/io/streams.hpp"
#include "server/policy/destination.hpp"

namespace roommate::server {

class ServerCore;
struct Session;

// The server end of TCP streams on one connection (REALITY or QUIC): one socket per CONNECT host:port stream.
// Bytes from a socket go to the stream; bytes from the stream are written to the socket and only then
// acknowledged (consumed), so a slow destination slows its own stream, not the connection.
class StreamRelay {
public:
  // session() names the logged-in session the streams belong to, or null before login.
  StreamRelay(ServerCore& server, std::function<Session*()> session);
  ~StreamRelay();
  StreamRelay(const StreamRelay&) = delete;
  StreamRelay& operator=(const StreamRelay&) = delete;

  // The connection that carries the streams. It must outlive this object, or close_all() come first.
  void bind(core::StreamCarrier& carrier);
  void close_all();
  std::size_t open() const noexcept { return tcps_.size(); }

  struct Tcp;

private:
  void on_connect(core::StreamId id, std::string_view authority);
  void on_data(core::StreamId id, std::span<const std::uint8_t> data);
  void on_fin(core::StreamId id);
  void on_closed(core::StreamId id);
  void on_writable(core::StreamId id);
  void refuse(core::StreamId id, StreamRefusal why);
  void close(core::StreamId id);
  void on_connected(core::StreamId id, int status);
  void on_read(core::StreamId id, std::span<const std::uint8_t> data);
  void on_end(core::StreamId id, int status);
  void to_socket(core::StreamId id, std::span<const std::uint8_t> data);
  void on_timer();
  bool take_token();

  ServerCore& server_;
  std::function<Session*()> session_;
  core::StreamCarrier* carrier_ = nullptr;
  std::map<core::StreamId, std::unique_ptr<Tcp>> tcps_;
  core::Timer timer_;
  double tokens_ = 0;
  std::chrono::milliseconds refilled_{0};
  std::array<char, 65536> rbuf_{};
};

}
