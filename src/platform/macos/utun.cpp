#include <cstring>

#include <fcntl.h>
#include <net/if.h>
#include <net/if_utun.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/sys_domain.h>
#include <unistd.h>

#include "platform/macos/route.hpp"

namespace roommate::platform::mac {

using core::Errc;
using core::fail;

core::Result<Utun> open_utun() {
  const int fd = ::socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
  if (fd < 0) {
    return fail(Errc::socket);
  }
  ctl_info info{};
  std::strncpy(info.ctl_name, UTUN_CONTROL_NAME, sizeof(info.ctl_name) - 1);
  if (::ioctl(fd, CTLIOCGINFO, &info) != 0) {
    ::close(fd);
    return fail(Errc::socket);
  }
  sockaddr_ctl sc{};
  sc.sc_len = sizeof(sc);
  sc.sc_family = AF_SYSTEM;
  sc.ss_sysaddr = AF_SYS_CONTROL;
  sc.sc_id = info.ctl_id;
  sc.sc_unit = 0;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&sc), sizeof(sc)) != 0) {
    ::close(fd);
    return fail(Errc::tun_open);
  }
  char name[IFNAMSIZ] = {};
  socklen_t len = sizeof(name);
  if (::getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_IFNAME, name, &len) != 0) {
    ::close(fd);
    return fail(Errc::socket);
  }
  ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
  ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  return Utun{fd, name};
}

core::Status configure_utun(const std::string& name, core::Ipv4 addr, unsigned mtu) {
  const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) {
    return fail(Errc::socket);
  }
  auto set_in = [](sockaddr_in& sa, std::uint32_t v) {
    sa.sin_len = sizeof(sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(v);
  };
  ifaliasreq ar{};
  std::strncpy(ar.ifra_name, name.c_str(), sizeof(ar.ifra_name) - 1);
  set_in(*reinterpret_cast<sockaddr_in*>(&ar.ifra_addr), addr.value);
  set_in(*reinterpret_cast<sockaddr_in*>(&ar.ifra_broadaddr), addr.value);
  set_in(*reinterpret_cast<sockaddr_in*>(&ar.ifra_mask), 0xffffffffu);
  bool ok = ::ioctl(s, SIOCAIFADDR, &ar) == 0;
  ifreq ifr{};
  std::strncpy(ifr.ifr_name, name.c_str(), sizeof(ifr.ifr_name) - 1);
  ifr.ifr_mtu = static_cast<int>(mtu);
  ok = ok && ::ioctl(s, SIOCSIFMTU, &ifr) == 0;
  ifreq fl{};
  std::strncpy(fl.ifr_name, name.c_str(), sizeof(fl.ifr_name) - 1);
  ok = ok && ::ioctl(s, SIOCGIFFLAGS, &fl) == 0;
  fl.ifr_flags = static_cast<short>(fl.ifr_flags | IFF_UP);
  ok = ok && ::ioctl(s, SIOCSIFFLAGS, &fl) == 0;
  ::close(s);
  return ok ? core::Status{} : fail(Errc::io);
}

core::Status add_utun_address6(const std::string& name, core::Ipv6 addr) {
  const int s = ::socket(AF_INET6, SOCK_DGRAM, 0);
  if (s < 0) {
    return fail(Errc::socket);
  }
  const auto set = [](sockaddr_in6& sa, core::Ipv6 a) {
    sa.sin6_len = sizeof(sa);
    sa.sin6_family = AF_INET6;
    const auto b = a.bytes();
    std::memcpy(&sa.sin6_addr, b.data(), b.size());
  };
  in6_aliasreq ar{};
  std::strncpy(ar.ifra_name, name.c_str(), sizeof(ar.ifra_name) - 1);
  set(ar.ifra_addr, addr);
  set(ar.ifra_prefixmask, core::Ipv6{~core::uint128{0}});
  ar.ifra_flags = IN6_IFF_NODAD;
  // ND6_INFINITE_LIFETIME; its header does not compile here.
  ar.ifra_lifetime.ia6t_vltime = 0xffffffff;
  ar.ifra_lifetime.ia6t_pltime = 0xffffffff;
  const bool ok = ::ioctl(s, SIOCAIFADDR_IN6, &ar) == 0;
  ::close(s);
  return ok ? core::Status{} : fail(Errc::io);
}

}
