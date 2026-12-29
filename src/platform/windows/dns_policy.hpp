#pragma once

#include <vector>

#include "core/base/net.hpp"

namespace roommate::platform::win {

// The system's rule that sends every lookup to the tunnel's DNS servers. Without it Windows may ask the servers of
// all networks at once and take the first answer. The rule outlives this process, so the next start removes it.
bool set_dns_rule(const std::vector<core::Ipv4>& servers);
void remove_dns_rule();

}
