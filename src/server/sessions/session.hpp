#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/quic/quic.hpp"
#include "core/transport/transport.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/wire/auth.hpp"
#include "core/wire/proto.hpp"
#include "server/policy/catalog_index.hpp"

namespace roommate::server {

using SendMessage = std::function<void(const core::proto::Message&)>;

// One device of a user. It outlives the device's connection for a while, so that the device can come back.
struct Session {
  core::auth::SessionId id{};
  std::string user_id;
  std::vector<std::uint8_t> secret;
  core::Ipv4 ip;
  std::unique_ptr<core::Tunnel> tunnel;

  // The connection it signed in over. After it is lost the session is `detached` until the device comes
  // back or `expiry` closes the session.
  std::unique_ptr<core::Pipe> ws_pipe;
  SendMessage control;
  bool detached = false;
  std::chrono::milliseconds detached_at{0};
  std::unique_ptr<core::Timer> expiry;

  // The QUIC connection, when there is one, and the machine that decides which of the two is used.
  std::unique_ptr<core::Pipe> quic_pipe;
  core::quic::Conn* quic = nullptr;
  std::unique_ptr<core::transport::TransportMachine> machine;
  std::unique_ptr<core::Timer> wake;

  Selection selection;
  // TCP stream payload: from the client to sockets, and from sockets to the client.
  std::uint64_t stream_up = 0;
  std::uint64_t stream_down = 0;
};

}
