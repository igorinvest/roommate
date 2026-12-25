#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "core/h2/h2.hpp"
#include "core/wire/capsule.hpp"
#include "server/sessions/link.hpp"
#include "server/stream_relay.hpp"

namespace roommate::server {

class ServerCore;
class H2Pipe;

// A client connection that speaks HTTP/2 inside its carrier (REALITY's TLS, or WebSocket binary
// messages): the extended CONNECT whose body carries the capsules (login as control capsules, then
// the tunnel), and plain CONNECT streams for TCP. The carrier supplies the byte transport.
class H2Link : public Link {
public:
  H2Link(ServerCore& server, std::uint64_t control_type);
  ~H2Link() override;

  void send_text(std::string_view json) override;
  std::unique_ptr<core::Pipe> make_pipe() override;
  void detach_pipe() override;
  bool streams() const override;

  // Capsule bytes into the tunnel stream; false when the carrier is backed up or closing.
  bool write_app(std::span<const std::uint8_t> bytes);

protected:
  // Bytes the HTTP/2 session wants sent; they must not be dropped.
  virtual void carrier_send(std::span<const std::uint8_t> bytes) = 0;
  // Bytes the carrier holds that the kernel has not taken yet.
  virtual std::size_t carrier_queued() const = 0;
  // Still able to carry the tunnel (not closing).
  virtual bool carrier_usable() const = 0;
  // The peer ended the session or broke the protocol: close the carrier.
  virtual void carrier_fail() = 0;
  // How many more bytes the session may hand to the carrier now.
  std::size_t carrier_room() const;
  // The carrier has drained: the session may send again.
  void carrier_drained();

  bool start_h2();
  bool h2_started() const noexcept { return h2_ != nullptr; }
  // Bytes from the peer. False when they break HTTP/2 (the caller closes).
  bool feed(std::span<const std::uint8_t> in);
  // Before the carrier goes: every TCP stream of this connection ends.
  void close_streams();

  ServerCore& server_;

private:
  void on_body(std::span<const std::uint8_t> body);

  std::uint64_t control_type_;
  core::capsule::StreamReader reader_;
  std::unique_ptr<core::h2::Http2Session> h2_;
  std::unique_ptr<StreamRelay> relay_;
  H2Pipe* pipe_ = nullptr;
};

}
