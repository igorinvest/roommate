#pragma once

#include <memory>

#include "core/base/errc.hpp"
#include "server/shard.hpp"

namespace roommate::server {

class WebSocketFront {
public:
  explicit WebSocketFront(Shard& shard);
  ~WebSocketFront();
  core::Status listen();
  void close();
  bool reload_certificate();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}
