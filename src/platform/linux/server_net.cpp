#include "platform/linux/server_net.hpp"

#include <unistd.h>

#include "core/io/address.hpp"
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
  // IPv6 may be switched off in the system. IPv4 works without it.
  tun_ipv6_ = req.addr6 && add_address(tun->name, *req.addr6);
  return tun->fd;
}

bool ServerNetSetup::ipv6() { return tun_ipv6_ && core::has_ipv6(); }

void ServerNetSetup::close_tun(int fd) { ::close(fd); }

}
