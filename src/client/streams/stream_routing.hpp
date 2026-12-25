#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>

#include "core/base/errc.hpp"
#include "core/io/loop.hpp"
#include "core/quic/quic.hpp"
#include "client/streams/stream_stack.hpp"
#include "client/connection/ws_client.hpp"

namespace roommate::client {

class WsCarrier;
class QuicCarrier;

class StreamRouting {
public:
  using Output = std::function<void(std::span<const std::uint8_t>)>;
  using Failed = std::function<void(core::Errc)>;

  StreamRouting(core::Loop& loop, Output to_tun, Failed failed);
  ~StreamRouting();
  StreamRouting(const StreamRouting&) = delete;
  StreamRouting& operator=(const StreamRouting&) = delete;

  void start_ws(WsClient* ws, bool wanted, unsigned mtu);
  void stop_ws();
  void use_quic(core::quic::Conn* conn, bool wanted, unsigned mtu);
  void drop_quic();
  void prefer_quic(bool quic);
  bool input(std::span<const std::uint8_t> packet);
  void reset();

  void quic_response(std::int64_t id, int status);
  void quic_data(std::int64_t id, std::span<const std::uint8_t> data);
  void quic_fin(std::int64_t id);
  void quic_closed(std::int64_t id);
  void quic_writable(std::int64_t id);

private:
  bool ensure_stack(unsigned mtu);
  void select_carrier();
  StreamCarrier* quic_carrier() const;

  core::Loop& loop_;
  Output to_tun_;
  Failed failed_;
  std::unique_ptr<StreamStack> stack_;
  std::unique_ptr<WsCarrier> ws_carrier_;
  std::unique_ptr<QuicCarrier> quic_carrier_;
  bool prefer_quic_ = false;
  bool active_ = false;
};

}
