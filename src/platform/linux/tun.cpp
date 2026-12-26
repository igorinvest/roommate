#include "platform/linux/tun.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <functional>
#include <vector>

#include <fcntl.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace roommate::platform::lnx {

using core::Errc;
using core::fail;

namespace {

class Netlink {
public:
  Netlink() : fd_(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE)) {}
  ~Netlink() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  Netlink(const Netlink&) = delete;
  Netlink& operator=(const Netlink&) = delete;

  bool ok() const noexcept { return fd_ >= 0; }

  core::Status request(std::vector<std::uint8_t>& msg) { return request(msg, nullptr); }

  core::Status request(std::vector<std::uint8_t>& msg, const std::function<void(const nlmsghdr*)>& on_reply) {
    auto* h = reinterpret_cast<nlmsghdr*>(msg.data());
    h->nlmsg_len = static_cast<std::uint32_t>(msg.size());
    h->nlmsg_flags = static_cast<std::uint16_t>(h->nlmsg_flags | NLM_F_REQUEST | NLM_F_ACK);
    h->nlmsg_seq = ++seq_;
    sockaddr_nl sa{};
    sa.nl_family = AF_NETLINK;
    if (::sendto(fd_, msg.data(), msg.size(), 0, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) < 0) {
      return fail(Errc::io);
    }
    std::array<std::uint8_t, 4096> buf{};
    for (;;) {
      auto n = ::recv(fd_, buf.data(), buf.size(), 0);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        return fail(Errc::io);
      }
      auto len = static_cast<std::size_t>(n);
      for (auto* r = reinterpret_cast<nlmsghdr*>(buf.data()); NLMSG_OK(r, len); r = NLMSG_NEXT(r, len)) {
        if (r->nlmsg_seq != seq_) {
          continue;
        }
        if (r->nlmsg_type == NLMSG_DONE) {
          return {};
        }
        if (r->nlmsg_type == NLMSG_ERROR) {
          auto* e = static_cast<nlmsgerr*>(NLMSG_DATA(r));
          if (e->error == 0 || e->error == -EEXIST) {
            return {};
          }
          return fail(Errc::io);
        }
        if (on_reply) {
          on_reply(r);
          if ((h->nlmsg_flags & NLM_F_ACK) == 0) {
            return {};
          }
        }
      }
    }
  }

private:
  int fd_;
  std::uint32_t seq_ = 0;
};

template <typename T>
std::vector<std::uint8_t> message(std::uint16_t type, std::uint16_t flags, const T& body) {
  std::vector<std::uint8_t> m(NLMSG_SPACE(sizeof(T)), 0);
  auto* h = reinterpret_cast<nlmsghdr*>(m.data());
  h->nlmsg_type = type;
  h->nlmsg_flags = flags;
  std::memcpy(NLMSG_DATA(h), &body, sizeof(T));
  return m;
}

void attr(std::vector<std::uint8_t>& m, std::uint16_t type, const void* data, std::size_t len) {
  const std::size_t off = NLMSG_ALIGN(m.size());
  m.resize(off + RTA_SPACE(len), 0);
  auto* a = reinterpret_cast<rtattr*>(m.data() + off);
  a->rta_type = type;
  a->rta_len = static_cast<std::uint16_t>(RTA_LENGTH(len));
  std::memcpy(RTA_DATA(a), data, len);
}

core::Result<int> ifindex(const std::string& name) {
  unsigned idx = ::if_nametoindex(name.c_str());
  if (idx == 0) {
    return fail(Errc::invalid_argument);
  }
  return static_cast<int>(idx);
}

std::uint32_t be32(std::uint32_t v) { return __builtin_bswap32(v); }

std::uint8_t family(const core::Ip& a) { return a.is_v4() ? AF_INET : AF_INET6; }

void addr_attr(std::vector<std::uint8_t>& m, std::uint16_t type, const core::Ip& a) {
  if (a.is_v4()) {
    const auto b = a.v4().bytes();
    attr(m, type, b.data(), b.size());
  } else {
    const auto b = a.v6().bytes();
    attr(m, type, b.data(), b.size());
  }
}

}

core::Result<Tun> open_tun(const std::string& name) {
  if (name.size() >= IFNAMSIZ) {
    return fail(Errc::invalid_argument);
  }
  int fd = ::open("/dev/net/tun", O_RDWR | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    return fail(Errc::tun_open);
  }
  ifreq ifr{};
  ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
  std::memcpy(ifr.ifr_name, name.data(), name.size());
  if (::ioctl(fd, TUNSETIFF, &ifr) < 0) {
    ::close(fd);
    return fail(Errc::tun_open);
  }
  return Tun{fd, std::string(ifr.ifr_name)};
}

core::Status configure_link(const std::string& name, core::Ipv4Prefix addr, unsigned mtu) {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  auto idx = ifindex(name);
  if (!idx) {
    return fail(idx.error());
  }

  ifinfomsg link{};
  link.ifi_family = AF_UNSPEC;
  link.ifi_index = *idx;
  link.ifi_flags = IFF_UP;
  link.ifi_change = IFF_UP;
  auto lm = message(RTM_NEWLINK, 0, link);
  std::uint32_t m = mtu;
  attr(lm, IFLA_MTU, &m, sizeof(m));
  if (auto s = nl.request(lm); !s) {
    return s;
  }

  return add_address(name, addr);
}

core::Status add_address(const std::string& name, core::Prefix addr) {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  auto idx = ifindex(name);
  if (!idx) {
    return fail(idx.error());
  }
  ifaddrmsg a{};
  a.ifa_family = family(addr.addr);
  a.ifa_prefixlen = addr.len;
  // Nobody else is on the interface who could have the same address.
  a.ifa_flags = addr.is_v4() ? 0 : IFA_F_NODAD;
  a.ifa_index = static_cast<std::uint32_t>(*idx);
  auto m = message(RTM_NEWADDR, NLM_F_CREATE | NLM_F_REPLACE, a);
  addr_attr(m, IFA_LOCAL, addr.addr);
  addr_attr(m, IFA_ADDRESS, addr.addr);
  return nl.request(m);
}

namespace {

core::Status dev_route(std::uint16_t type, std::uint16_t flags, const std::string& name, core::Prefix dst) {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  auto idx = ifindex(name);
  if (!idx) {
    return fail(idx.error());
  }
  rtmsg r{};
  r.rtm_family = family(dst.addr);
  r.rtm_dst_len = dst.len;
  r.rtm_table = RT_TABLE_MAIN;
  r.rtm_protocol = RTPROT_STATIC;
  r.rtm_scope = RT_SCOPE_LINK;
  r.rtm_type = RTN_UNICAST;
  auto rm = message(type, flags, r);
  addr_attr(rm, RTA_DST, dst.network());
  std::uint32_t oif = static_cast<std::uint32_t>(*idx);
  attr(rm, RTA_OIF, &oif, sizeof(oif));
  return nl.request(rm);
}

}

core::Status add_route(const std::string& name, core::Prefix dst) {
  return dev_route(RTM_NEWROUTE, NLM_F_CREATE | NLM_F_REPLACE, name, dst);
}

core::Status del_route(const std::string& name, core::Prefix dst) { return dev_route(RTM_DELROUTE, 0, name, dst); }

core::Status block_ipv6(bool on) {
  if (::access("/proc/sys/net/ipv6", F_OK) != 0) {
    return {};  // a kernel without IPv6
  }
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  // Two halves: more specific than a default route, so it stays as it is and applies again afterwards.
  for (const std::uint8_t first : {std::uint8_t{0x00}, std::uint8_t{0x80}}) {
    rtmsg r{};
    r.rtm_family = AF_INET6;
    r.rtm_dst_len = 1;
    r.rtm_table = RT_TABLE_MAIN;
    r.rtm_protocol = RTPROT_STATIC;
    r.rtm_type = RTN_UNREACHABLE;
    auto m = on ? message(RTM_NEWROUTE, NLM_F_CREATE | NLM_F_REPLACE, r) : message(RTM_DELROUTE, 0, r);
    const std::array<std::uint8_t, 16> dst{first};
    attr(m, RTA_DST, dst.data(), dst.size());
    if (auto s = nl.request(m); !s) {
      return s;
    }
  }
  return {};
}

namespace {

std::vector<std::uint8_t> route_msg(std::uint16_t type, std::uint16_t flags, core::Ipv4Prefix dst,
                                    const RouteInfo& via) {
  rtmsg r{};
  r.rtm_family = AF_INET;
  r.rtm_dst_len = dst.len;
  r.rtm_table = RT_TABLE_MAIN;
  r.rtm_protocol = RTPROT_STATIC;
  r.rtm_scope = via.gateway ? RT_SCOPE_UNIVERSE : RT_SCOPE_LINK;
  r.rtm_type = RTN_UNICAST;
  auto m = message(type, flags, r);
  std::uint32_t net = be32(dst.network().value);
  attr(m, RTA_DST, &net, sizeof(net));
  if (via.gateway) {
    std::uint32_t gw = be32(via.gateway->value);
    attr(m, RTA_GATEWAY, &gw, sizeof(gw));
  }
  std::uint32_t oif = static_cast<std::uint32_t>(via.oif);
  attr(m, RTA_OIF, &oif, sizeof(oif));
  return m;
}

}

core::Result<RouteInfo> get_route(core::Ipv4 dst) {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  rtmsg r{};
  r.rtm_family = AF_INET;
  r.rtm_dst_len = 32;
  auto m = message(RTM_GETROUTE, 0, r);
  std::uint32_t d = be32(dst.value);
  attr(m, RTA_DST, &d, sizeof(d));
  RouteInfo info;
  bool got = false;
  auto* h = reinterpret_cast<nlmsghdr*>(m.data());
  h->nlmsg_flags = 0;
  auto st = nl.request(m, [&](const nlmsghdr* reply) {
    if (reply->nlmsg_type != RTM_NEWROUTE) {
      return;
    }
    auto* rm = static_cast<const rtmsg*>(NLMSG_DATA(reply));
    auto len = RTM_PAYLOAD(reply);
    for (auto* a = RTM_RTA(rm); RTA_OK(a, len); a = RTA_NEXT(a, len)) {
      if (a->rta_type == RTA_GATEWAY && RTA_PAYLOAD(a) == 4) {
        std::uint32_t gw = 0;
        std::memcpy(&gw, RTA_DATA(a), 4);
        info.gateway = core::Ipv4{be32(gw)};
      } else if (a->rta_type == RTA_OIF && RTA_PAYLOAD(a) == 4) {
        std::memcpy(&info.oif, RTA_DATA(a), 4);
      }
    }
    got = true;
  });
  if (!st || !got || info.oif == 0) {
    return fail(Errc::io);
  }
  return info;
}

bool parse_default_route(const nlmsghdr* msg, RouteInfo& out, std::uint32_t& priority) {
  if (msg->nlmsg_type != RTM_NEWROUTE && msg->nlmsg_type != RTM_DELROUTE) {
    return false;
  }
  auto* rm = static_cast<const rtmsg*>(NLMSG_DATA(msg));
  if (rm->rtm_family != AF_INET || rm->rtm_dst_len != 0 || rm->rtm_type != RTN_UNICAST) {
    return false;
  }
  std::uint32_t table = rm->rtm_table;
  RouteInfo info;
  priority = 0;
  auto len = RTM_PAYLOAD(msg);
  for (auto* a = RTM_RTA(rm); RTA_OK(a, len); a = RTA_NEXT(a, len)) {
    if (a->rta_type == RTA_GATEWAY && RTA_PAYLOAD(a) == 4) {
      std::uint32_t gw = 0;
      std::memcpy(&gw, RTA_DATA(a), 4);
      info.gateway = core::Ipv4{be32(gw)};
    } else if (a->rta_type == RTA_OIF && RTA_PAYLOAD(a) == 4) {
      std::memcpy(&info.oif, RTA_DATA(a), 4);
    } else if (a->rta_type == RTA_TABLE && RTA_PAYLOAD(a) == 4) {
      std::memcpy(&table, RTA_DATA(a), 4);
    } else if (a->rta_type == RTA_PRIORITY && RTA_PAYLOAD(a) == 4) {
      std::memcpy(&priority, RTA_DATA(a), 4);
    }
  }
  if (table != RT_TABLE_MAIN || info.oif == 0) {
    return false;
  }
  out = info;
  return true;
}

core::Result<RouteInfo> get_default_route() {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  rtmsg r{};
  r.rtm_family = AF_INET;
  auto m = message(RTM_GETROUTE, NLM_F_DUMP, r);
  std::optional<RouteInfo> best;
  std::uint32_t best_prio = 0;
  auto st = nl.request(m, [&](const nlmsghdr* reply) {
    RouteInfo info;
    std::uint32_t prio = 0;
    if (parse_default_route(reply, info, prio) && (!best || prio < best_prio)) {
      best = info;
      best_prio = prio;
    }
  });
  if (!st || !best) {
    return fail(Errc::io);
  }
  return *best;
}

core::Status add_route_via(core::Ipv4Prefix dst, const RouteInfo& via) {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  auto m = route_msg(RTM_NEWROUTE, NLM_F_CREATE | NLM_F_REPLACE, dst, via);
  return nl.request(m);
}

core::Status del_route_via(core::Ipv4Prefix dst, const RouteInfo& via) {
  Netlink nl;
  if (!nl.ok()) {
    return fail(Errc::socket);
  }
  auto m = route_msg(RTM_DELROUTE, 0, dst, via);
  return nl.request(m);
}

}
