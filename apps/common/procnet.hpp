#pragma once

#include <cstdint>
#include <string>

#include "core/base/net.hpp"

namespace roommate::app {

// A UDP socket is bound to the port and not connected (IPv4 or IPv6), from /proc/net.
bool udp_bound(std::uint16_t port);
// Another socket has the address and port, so a server cannot listen there.
bool port_taken(core::Endpoint at, bool udp);
// The program that has the port, as `ss` names it; empty when nothing does or this account may not see it.
std::string port_owner(std::uint16_t port, bool udp);

}
