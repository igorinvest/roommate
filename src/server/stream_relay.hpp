#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string_view>

#include "core/base/lifetime.hpp"
#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/io/streams.hpp"
#include "server/policy/destination.hpp"

namespace roommate::server {

class ServerCore;
struct StreamUser;

// The server end of TCP streams on one connection: one socket per CONNECT host:port stream.
// Bytes from a socket go to the stream; bytes from the stream are written to the socket and only then
// acknowledged (consumed), so a slow destination slows its own stream, not the connection.
class StreamRelay {
public:
  // What a stream may ask for: only addresses, or names too, which the server then looks up.
  enum class Accepts : std::uint8_t { addresses, names };

  // user() is whose streams these are, or null before they have signed in.
  StreamRelay(ServerCore& server, std::function<StreamUser*()> user, Accepts accepts = Accepts::addresses);
  ~StreamRelay();
  StreamRelay(const StreamRelay&) = delete;
  StreamRelay& operator=(const StreamRelay&) = delete;

  // The connection that carries the streams. It must outlive this object, or close_all() come first.
  void bind(core::StreamCarrier& carrier);
  void close_all();
  // A stream asks for "host:port". Called by the carrier, or by the front when it decides itself which requests are
  // streams.
  void connect(core::StreamId id, std::string_view authority);
  std::size_t open() const noexcept { return tcps_.size(); }

  struct Tcp;

private:
  void open_socket(core::StreamId id, const core::Destination& dst);
  void give_up(core::StreamId id, StreamRefusal why);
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
  std::function<StreamUser*()> user_;
  Accepts accepts_;
  core::StreamCarrier* carrier_ = nullptr;
  std::map<core::StreamId, std::unique_ptr<Tcp>> tcps_;
  core::Timer timer_;
  double tokens_ = 0;
  std::chrono::milliseconds refilled_{0};
  core::Lifetime lifetime_;
  std::array<char, 65536> rbuf_{};
};

}
