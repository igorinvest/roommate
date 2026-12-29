#pragma once

#include <vector>

#include "core/base/net.hpp"
#include "core/wire/capsule.hpp"

namespace roommate::platform {

// For routes: the whole of IPv4 or IPv6 comes as two halves, which leave the default route as it is.
std::vector<core::Prefix> ranges_to_prefixes(const std::vector<core::capsule::IpRange>& ranges);

// Whether such routes take all of IPv4.
bool take_all_ipv4(const std::vector<core::Prefix>& routes);
// Whether they take all of IPv4 but not all of IPv6, which would go around the tunnel.
bool leave_ipv6_out(const std::vector<core::Prefix>& routes);

}
