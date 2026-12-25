#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "core/base/errc.hpp"

namespace roommate::core {

using StreamId = std::int64_t;

// What happens on the TCP streams of a connection. A handler may call back into the carrier or destroy it.
struct StreamHandlers {
  std::function<void(StreamId, std::string_view authority)> on_connect{};  // server: answer with accept() or refuse()
  std::function<void(StreamId, int status)> on_response{};                 // client: the server's answer to open()
  std::function<void(StreamId, std::span<const std::uint8_t>)> on_data{};
  std::function<void(StreamId)> on_fin{};
  std::function<void(StreamId)> on_closed{};
  std::function<void(StreamId)> on_writable{};  // after write() asked to pause
};

// A connection that carries TCP streams beside the tunnel, each one a plain CONNECT host:port. HTTP/2 (inside
// REALITY or WebSocket) and HTTP/3 (over QUIC) both are one, so nothing else has to know which it uses.
class StreamCarrier {
public:
  virtual ~StreamCarrier() = default;

  // Set before the first stream. A server without on_connect refuses every stream.
  virtual void set_handlers(StreamHandlers handlers) = 0;

  virtual Result<StreamId> open(std::string_view authority) = 0;
  virtual void accept(StreamId id) = 0;
  virtual void refuse(StreamId id, int status) = 0;
  // Takes the bytes of an open stream; false asks the caller to stop reading until on_writable.
  virtual bool write(StreamId id, std::span<const std::uint8_t> data) = 0;
  virtual void finish(StreamId id) = 0;
  virtual void reset(StreamId id) = 0;
  // Received bytes have left the receiver's buffers: the peer may send as many again.
  virtual void consumed(StreamId id, std::size_t n) = 0;
};

}
