#pragma once

#include <memory>
#include <string>
#include <vector>

#include "client/platform.hpp"
#include "client/settings.hpp"
#include "core/base/errc.hpp"
#include "core/tunnel/shaping.hpp"

namespace roommate::client {

class Client {
public:
  static core::Result<std::unique_ptr<Client>> create(ClientSettings settings, Platform platform, ClientCallbacks cb,
                                                      std::shared_ptr<core::TrafficShaping> shaping = nullptr);
  virtual ~Client() = default;

  virtual core::Status run() = 0;
  virtual void stop() = 0;
  // The device slept: finds out within seconds whether the connection still works.
  virtual void woke() = 0;
  virtual void select(std::vector<std::string> services) = 0;
};

}
