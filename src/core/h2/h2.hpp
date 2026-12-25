#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "core/base/errc.hpp"

namespace roommate::core::h2 {

inline constexpr std::string_view connect_ip_protocol = "connect-ip";
inline constexpr std::string_view connect_ip_path = "/.well-known/masque/ip/*/*/";

// Bytes a carrier may hold before the session keeps frames back (Callbacks::send_room), and the
// unsent bytes its kernel socket may hold (TCP_NOTSENT_LOWAT). Small, so the tunnel waits behind at
// most this much bulk data; the socket still keeps a full congestion window in flight.
inline constexpr std::size_t carrier_backlog = 64u << 10;
inline constexpr int socket_unsent = 32 << 10;

struct Http2Request {
  std::string method;
  std::string protocol;
  std::string scheme;
  std::string authority;
  std::string path;
};

// Events are delivered after feed() (or the call that caused them) has left nghttp2, never from inside
// it, so a callback may call back into the Session or destroy it.
struct Http2Callbacks {
  std::function<void(std::span<const std::uint8_t>)> send;
  // How many more bytes the carrier wants now (null: no limit). While it wants none, frames stay in the
  // session, where the tunnel goes first and TCP streams take turns; call resume() when it has room.
  // Keeping the backlog here instead of in socket buffers is what keeps the tunnel (DNS, calls, pings)
  // from waiting behind a bulk download.
  std::function<std::size_t()> send_room;

  // The tunnel: one extended CONNECT stream (RFC 8441, :protocol = connect-ip) whose body is a capsule
  // stream. on_end means the tunnel stream or the whole connection is gone.
  std::function<bool(const Http2Request&)> on_request;
  std::function<void(int status)> on_response;
  std::function<void(std::span<const std::uint8_t>)> on_body;
  std::function<void()> on_end;

  // TCP streams: plain CONNECT host:port (RFC 9113 §8.5). The server answers each with accept() or
  // refuse(). Data must be acknowledged with consumed() once it has left the receiver's buffers; that
  // is what opens the peer's flow-control window again.
  std::function<void(std::int32_t id, std::string_view authority)> on_connect;
  std::function<void(std::int32_t id, int status)> on_connect_response;
  std::function<void(std::int32_t id, std::span<const std::uint8_t>)> on_stream_data;
  std::function<void(std::int32_t id)> on_stream_fin;
  std::function<void(std::int32_t id)> on_stream_closed;
  std::function<void(std::int32_t id)> on_stream_writable;
};

struct Http2Settings {
  std::uint32_t window = 16u << 20;          // connection and tunnel stream
  std::uint32_t stream_window = 1u << 20;    // each TCP stream
  std::size_t max_queued = 4u << 20;         // tunnel: send() refuses above this
  std::size_t stream_queued = 256u << 10;    // one TCP stream: write() asks to pause above this
  std::size_t session_queued = 8u << 20;     // all TCP streams together
  std::uint32_t max_streams = 257;
  // Stream shaping: bytes of padding to send with a TCP stream's write number `index` of `n`
  // bytes. The padding is a padding capsule (padding_type) on the tunnel stream, queued with the data
  // so both leave in the same flush and so in the same TLS record. Null: no padding.
  std::function<std::size_t(std::size_t index, std::size_t n)> stream_padding;
  std::uint64_t padding_type = 0x2b7e5ad1;
};

class Http2Session {
public:
  static Result<std::unique_ptr<Http2Session>> client(Http2Callbacks cb, Http2Request req, Http2Settings s = {});
  static Result<std::unique_ptr<Http2Session>> server(Http2Callbacks cb, Http2Settings s = {});
  ~Http2Session();
  Http2Session(const Http2Session&) = delete;
  Http2Session& operator=(const Http2Session&) = delete;

  Status feed(std::span<const std::uint8_t> in);
  // The carrier has room again (see Callbacks::send_room).
  void resume();
  bool send(std::span<const std::uint8_t> body);
  // Tunnel bytes not yet handed to the carrier.
  std::size_t queued() const noexcept;
  bool ended() const noexcept;

  Result<std::int32_t> open(std::string_view authority);
  void accept(std::int32_t id);
  void refuse(std::int32_t id, int status);
  // Always takes the bytes; false asks the caller to stop reading until on_stream_writable.
  bool write(std::int32_t id, std::span<const std::uint8_t> data);
  void finish(std::int32_t id);
  void reset(std::int32_t id);
  void consumed(std::int32_t id, std::size_t n);
  std::size_t streams() const noexcept;
  std::size_t stream_bytes_queued() const noexcept;

  struct Impl;

private:
  explicit Http2Session(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}
