#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "client/platform.hpp"
#include "client/settings.hpp"
#include "core/base/errc.hpp"
#include "core/tunnel/shaping.hpp"
#include "core/wire/proto.hpp"
#include "log/log.hpp"

namespace roommate::client {

inline constexpr std::size_t most_servers = 5;

struct ServerSetup {
  // The routing is always that of the server: its list, or everything.
  ClientSettings settings;
  std::shared_ptr<core::TrafficShaping> shaping;
  // Null where the client's sockets never go through the tunnel.
  std::shared_ptr<SocketProtect> protect;
  // May carry the sites of a server that is down, when it has them too.
  bool takes_over = true;
  // What the server told in an earlier run. Without it, nothing is known about its sites until it is connected.
  std::optional<core::proto::CatalogReply> list;
  bool everything = false;
};

struct SeveralCallbacks {
  // Of all together: connected as soon as one server is. `address` is that of the device.
  std::function<void(const StatusInfo&)> on_status;
  // Of one server. `stopped` without an error: it is not needed now, because one before it carries everything.
  std::function<void(std::size_t server, const StatusInfo&)> on_server;
  std::function<void(std::size_t server, const core::proto::CatalogReply&)> on_list;
  std::function<void(std::size_t server, const core::proto::Ways&)> on_ways;
  std::function<void(std::size_t server, log::Level, log::Event, std::span<const log::LogField>)> log;
};

// A client of several servers at once. Each site goes to the first server in the order that has it (order.hpp).
//
// The device has one tunnel, which belongs to this class. Each connection is a ClientCore of its own whose "device" is
// this class, so it signs in, reconnects and changes its way in as if it were the only one.
class SeveralServers {
public:
  // `platform.protect` is not used: each server has its own.
  static core::Result<std::unique_ptr<SeveralServers>> create(std::vector<ServerSetup> servers, Platform platform,
                                                              SeveralCallbacks callbacks);
  virtual ~SeveralServers() = default;

  // Until stop(), or until no server can be used any more: then with the reason.
  virtual core::Status run() = 0;
  // These may be called from any thread.
  virtual void stop() = 0;
  virtual void woke() = 0;
  virtual void select(std::size_t server, std::vector<std::string> services) = 0;
  // A new order, the first one first, and for each server (by its number, not its place) whether it takes over.
  virtual void arrange(std::vector<std::size_t> sequence, std::vector<bool> takes_over) = 0;
};

}
