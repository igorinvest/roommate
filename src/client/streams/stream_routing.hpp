#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>

#include "client/streams/stream_stack.hpp"
#include "core/base/errc.hpp"
#include "core/io/loop.hpp"
#include "core/io/streams.hpp"

namespace roommate::client {

// Which connection carries the TCP streams: the one the client signed in over, or QUIC. TCP leaves the packet
// path while there is one.
class StreamRouting {
public:
  using Output = std::function<void(std::span<const std::uint8_t>)>;
  using Failed = std::function<void(core::Errc)>;

  StreamRouting(core::Loop& loop, Output to_tun, Failed failed);
  ~StreamRouting();
  StreamRouting(const StreamRouting&) = delete;
  StreamRouting& operator=(const StreamRouting&) = delete;

  // A carrier is null when its connection carries no streams. stop_ws() and drop_quic() end the flows of one;
  // it may be gone already.
  void start_ws(core::StreamCarrier* ws, unsigned mtu);
  void stop_ws();
  void use_quic(core::StreamCarrier* quic, unsigned mtu);
  void drop_quic();
  void prefer_quic(bool quic);
  bool input(std::span<const std::uint8_t> packet);
  void reset();

private:
  bool ensure_stack(unsigned mtu);
  void listen(core::StreamCarrier* carrier);
  void remove(core::StreamCarrier*& carrier);
  void select_carrier();

  core::Loop& loop_;
  Output to_tun_;
  Failed failed_;
  std::unique_ptr<StreamStack> stack_;
  core::StreamCarrier* ws_ = nullptr;
  core::StreamCarrier* quic_ = nullptr;
  bool prefer_quic_ = false;
};

}
