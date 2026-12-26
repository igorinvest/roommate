#pragma once

#include <cstddef>
#include <functional>
#include <memory>

#include "core/base/errc.hpp"
#include "server/settings.hpp"

namespace roommate::server {

class ServerCore;

// The relay: an HTTPS proxy for browsers and other programs without our client. A program opens an HTTP/2
// connection and asks for each site with CONNECT and its user's key; every such request becomes a stream. Without a
// right key it is a web server with nothing to show.
class RelayFront {
public:
  // `websocket` takes connections of WebSocket clients, which come to the same port; null: there are none.
  RelayFront(ServerCore& server, const RelaySettings& settings, std::function<void(int fd)> websocket);
  ~RelayFront();
  core::Status listen();
  void close();
  bool reload_certificate();
  // Ends the connections of users who are no longer active. Returns how many.
  std::size_t users_changed();

  struct Impl;

private:
  std::unique_ptr<Impl> impl_;
};

}
