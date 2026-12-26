#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"

struct nlmsghdr;

namespace roommate::platform::lnx {

struct Tun {
  int fd = -1;
  std::string name;
};

core::Result<Tun> open_tun(const std::string& name);

core::Status configure_link(const std::string& name, core::Ipv4Prefix addr, unsigned mtu);
core::Status add_address(const std::string& name, core::Prefix addr);

core::Status add_route(const std::string& name, core::Prefix dst);
core::Status del_route(const std::string& name, core::Prefix dst);

// Makes every IPv6 address outside the local networks unreachable, or undoes that. For a tunnel that carries
// IPv4 only: with all traffic in it, IPv6 would go around it.
core::Status block_ipv6(bool on);

struct RouteInfo {
  std::optional<core::Ipv4> gateway;
  int oif = 0;
};

core::Result<RouteInfo> get_route(core::Ipv4 dst);
core::Status add_route_via(core::Ipv4Prefix dst, const RouteInfo& via);
core::Status del_route_via(core::Ipv4Prefix dst, const RouteInfo& via);
core::Result<RouteInfo> get_default_route();
bool parse_default_route(const nlmsghdr* msg, RouteInfo& out, std::uint32_t& priority);

}
