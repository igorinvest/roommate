#pragma once

#include <array>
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

struct Ipv6Prefix {
  std::array<std::uint8_t, 16> addr{};
  std::uint8_t len = 0;
};

core::Result<Gateway> route_get(core::Ipv4 dst, bool exact_default);
core::Status route_add(core::Ipv4Prefix p, const Gateway& gw);
core::Status route_del(core::Ipv4Prefix p, const Gateway& gw);
core::Status route_reject6(const Ipv6Prefix& p, bool add);

struct Utun {
  int fd = -1;
  std::string name;
};

core::Result<Utun> open_utun();
core::Status configure_utun(const std::string& name, core::Ipv4 addr, unsigned mtu);

std::string gateway_line(const Gateway& gw);
std::optional<Gateway> parse_gateway(const std::string& addr, const std::string& ifindex);

}
