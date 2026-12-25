#pragma once

#include <memory>

#include "core/base/errc.hpp"

namespace roommate::server {

class ServerCore;

class WebSocketFront {
public:
  explicit WebSocketFront(ServerCore& server);
  ~WebSocketFront();
  core::Status listen();
  void close();
  bool reload_certificate();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}
