#pragma once

#include <functional>
#include <map>
#include <memory>

#include "core/base/errc.hpp"
#include "core/io/loop.hpp"
#include "core/io/tcp.hpp"
#include "server/settings.hpp"

namespace roommate::server {

class ServerCore;

// One TCP port for two kinds of HTTPS connections. It looks at a connection's first message without taking it from
// the socket, and then hands over the untouched connection: browsers offer HTTP/2 there, our WebSocket clients only
// HTTP/1.1.
class SharedPort {
public:
  // Takes over the socket.
  using Take = std::function<void(int fd)>;

  SharedPort(ServerCore& server, Take http2, Take other);
  ~SharedPort();
  SharedPort(const SharedPort&) = delete;
  SharedPort& operator=(const SharedPort&) = delete;

  core::Status listen(const core::Endpoint& at, const std::string& congestion);
  void close();

private:
  struct Waiting;

  void on_accept();
  void look(int fd);
  void drop(int fd);

  ServerCore& server_;
  Take http2_;
  Take other_;
  std::unique_ptr<core::TcpListener> listener_;
  std::map<int, std::unique_ptr<Waiting>> waiting_;
};

}
