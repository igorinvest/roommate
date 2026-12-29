#include "platform/common/tunnel_routes.hpp"

#include <algorithm>
#include <array>

#include "core/base/ranges.hpp"

namespace roommate::platform {

namespace {

// The two halves of all addresses of the same kind as `all`.
std::array<core::Prefix, 2> halves_of(const core::Prefix& all) {
  if (all.is_v4()) {
    return {core::Ipv4Prefix{core::Ipv4{0}, 1}, core::Ipv4Prefix{core::Ipv4{0x80000000u}, 1}};
  }
  return {core::Ipv6Prefix{core::Ipv6{0}, 1}, core::Ipv6Prefix{core::Ipv6{core::uint128{1} << 127}, 1}};
}

bool take_all(const std::vector<core::Prefix>& routes, const core::Prefix& all) {
  const auto halves = halves_of(all);
  return std::all_of(halves.begin(), halves.end(), [&routes](const core::Prefix& half) {
    return std::find(routes.begin(), routes.end(), half) != routes.end();
  });
}

}

std::vector<core::Prefix> ranges_to_prefixes(const std::vector<core::capsule::IpRange>& ranges) {
  std::vector<core::Prefix> out;
  for (const auto& p : core::capsule::from_ip_ranges(ranges).to_prefixes()) {
    if (p.len == 0) {
      const auto halves = halves_of(p);
      out.insert(out.end(), halves.begin(), halves.end());
    } else {
      out.push_back(p);
    }
  }
  return out;
}

bool take_all_ipv4(const std::vector<core::Prefix>& routes) { return take_all(routes, core::Ipv4Prefix{}); }

bool leave_ipv6_out(const std::vector<core::Prefix>& routes) {
  return take_all_ipv4(routes) && !take_all(routes, core::Ipv6Prefix{});
}

}
