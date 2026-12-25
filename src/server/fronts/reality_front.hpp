#pragma once

#include <memory>

#include "core/base/errc.hpp"
#include "server/settings.hpp"

namespace roommate::server {

class ServerCore;

class RealityFront {
public:
  RealityFront(ServerCore& server, RealitySettings settings);
  ~RealityFront();
  core::Status listen();
  void close();

  struct Impl;

private:
  std::unique_ptr<Impl> impl_;
};

}
