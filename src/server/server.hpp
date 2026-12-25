#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

#include "core/base/errc.hpp"
#include "server/platform.hpp"
#include "server/settings.hpp"
#include "server/stats.hpp"

namespace roommate::server {

class Server {
public:
  static core::Result<std::unique_ptr<Server>> create(ServerSettings settings, ServerHooks hooks);
  virtual ~Server() = default;

  virtual core::Status run() = 0;
  virtual void stop() = 0;
  virtual ServerStats stats() const = 0;
  virtual void policy_changed() = 0;
  virtual void reload_certificates() = 0;
  // The users behind ServerHooks::auth changed: closes every session, connected or waiting to resume,
  // whose user is no longer active. `done` gets the number closed, on the server's loop thread;
  // it is not called if the server stops first.
  virtual void users_changed(std::function<void(std::size_t closed)> done) = 0;
  // One entry per user who had a session since the server started, ordered by user. `done` is called
  // on the server's loop thread; not if the server stops first.
  virtual void traffic(std::function<void(std::vector<UserTraffic>)> done) = 0;
};

}
