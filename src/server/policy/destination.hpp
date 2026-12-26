#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::server {

// Why a TCP stream was not opened. Logged as a code; never with the destination.
enum class StreamRefusal : std::uint8_t {
  none = 0,
  disabled = 1,
  login = 2,
  malformed = 3,
  limit = 4,
  rate = 5,
  policy = 6,
  special = 7,
  own = 8,
  pool = 9,
  port = 10,
  connect = 11,
  timeout = 12,
  name = 13,
};

// The HTTP status the client gets: 403 for any destination rule, so a refusal and a missing service
// look alike; 429 for limits; 502/504 when the connect itself fails.
int http_status(StreamRefusal r) noexcept;

// Addresses a stream must never reach: this host, private and shared networks, link-local,
// multicast, reserved. The documentation ranges (TEST-NET) are left to routing.
bool special_v4(core::Ipv4 a) noexcept;
// The same for IPv6, the other way round: only the public internet is allowed, without the parts of it that
// have an IPv4 address inside or are no real destinations.
bool special_v6(core::Ipv6 a) noexcept;
bool special(const core::Ip& a) noexcept;

struct PortRange {
  std::uint16_t first = 0;
  std::uint16_t last = 0;
  bool operator==(const PortRange&) const = default;
};

// The ports clients may reach on the internet, over streams or packets.
struct PortRules {
  // Mail delivery: the usual way a VPN is used for spam. Mail apps send on 465 and 587.
  std::vector<std::uint16_t> blocked{25};
  // Only `allowed` is open then; `blocked` still applies.
  bool only_allowed = false;
  // Web; mail apps; calls; notifications of Apple and Google; calls.
  std::vector<PortRange> allowed{{80, 80},   {443, 443},   {465, 465},   {587, 587},   {993, 993},
                                 {995, 995}, {3478, 3481}, {5223, 5223}, {5228, 5230}, {19302, 19309}};
  bool operator==(const PortRules&) const = default;
};

// `dns`: the servers clients were given for names; the allowed list never closes them.
bool port_open(const PortRules& rules, std::span<const core::Ipv4> dns, const core::Destination& dst) noexcept;

// The same for a packet. With only_allowed, ping passes and other traffic without ports does not.
bool packet_open(const PortRules& rules, std::span<const core::Ipv4> dns, std::span<const std::uint8_t> pkt) noexcept;

// "a.b.c.d:port" or "[address]:port" with port 1..65535. Names are not accepted: the client sends the address it saw.
std::optional<core::Destination> parse_authority(std::string_view authority) noexcept;

struct NamedDestination {
  std::string name;  // in lower case, without a dot at the end
  std::uint16_t port = 0;
};
// "name:port", for clients that leave it to the server to look the name up.
std::optional<NamedDestination> parse_named_authority(std::string_view authority);

}
