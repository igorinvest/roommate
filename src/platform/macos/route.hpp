#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"

namespace roommate::platform::mac {

struct Gateway {
  std::optional<core::Ipv4> addr;
  unsigned ifindex = 0;
};

core::Result<Gateway> route_get(core::Ipv4 dst, bool exact_default);
core::Status route_add(core::Prefix p, const Gateway& gw);
core::Status route_del(core::Prefix p, const Gateway& gw);
core::Status route_reject6(core::Ipv6Prefix p, bool add);

struct Utun {
  int fd = -1;
  std::string name;
};

core::Result<Utun> open_utun();
core::Status configure_utun(const std::string& name, core::Ipv4 addr, unsigned mtu);
core::Status add_utun_address6(const std::string& name, core::Ipv6 addr);

std::string gateway_line(const Gateway& gw);
std::optional<Gateway> parse_gateway(const std::string& addr, const std::string& ifindex);

}
