#include "platform/linux/server_net.hpp"

#include <unistd.h>

#include "platform/linux/tun.hpp"

namespace roommate::platform::lnx {

core::Result<int> ServerNetSetup::open_tun(const server::TunRequest& req) {
  auto tun = lnx::open_tun(req.name);
  if (!tun) {
    return core::fail(tun.error());
  }
  if (auto s = configure_link(tun->name, req.addr, req.mtu); !s) {
    ::close(tun->fd);
    return core::fail(s.error());
  }
  return tun->fd;
}

void ServerNetSetup::close_tun(int fd) { ::close(fd); }

}
