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
  // Takes over a connection that came to a port of another front.
  void take(int fd);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}
