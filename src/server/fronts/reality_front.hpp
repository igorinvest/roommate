#pragma once

#include <memory>

#include "core/base/errc.hpp"
#include "server/settings.hpp"
#include "server/shard.hpp"

namespace roommate::server {

class RealityFront {
public:
  RealityFront(Shard& shard, RealitySettings settings);
  ~RealityFront();
  core::Status listen();
  void close();

  struct Impl;

private:
  std::unique_ptr<Impl> impl_;
};

}
