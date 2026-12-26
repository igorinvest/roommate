#include "server/policy/destination.hpp"

#include <algorithm>
#include <array>

#include "core/base/text.hpp"
#include "core/wire/packet.hpp"

namespace roommate::server {

int http_status(StreamRefusal r) noexcept {
  switch (r) {
    case StreamRefusal::none:
      return 200;
    case StreamRefusal::malformed:
      return 400;
    case StreamRefusal::limit:
    case StreamRefusal::rate:
      return 429;
    case StreamRefusal::connect:
    case StreamRefusal::name:
      return 502;
    case StreamRefusal::timeout:
      return 504;
    default:
      return 403;
  }
}

bool special_v4(core::Ipv4 a) noexcept {
  static constexpr std::array<std::pair<std::uint32_t, std::uint8_t>, 10> blocked = {{
      {0x00000000u, 8},   // 0.0.0.0/8 "this network"
      {0x0a000000u, 8},   // 10.0.0.0/8
      {0x64400000u, 10},  // 100.64.0.0/10 shared (CGNAT)
      {0x7f000000u, 8},   // 127.0.0.0/8 loopback
      {0xa9fe0000u, 16},  // 169.254.0.0/16 link-local
      {0xac100000u, 12},  // 172.16.0.0/12
      {0xc0000000u, 24},  // 192.0.0.0/24 IETF protocol assignments
      {0xc0a80000u, 16},  // 192.168.0.0/16
      {0xe0000000u, 4},   // 224.0.0.0/4 multicast
      {0xf0000000u, 4},   // 240.0.0.0/4 reserved and broadcast
  }};
  for (const auto& [net, len] : blocked) {
    if (core::Ipv4Prefix{core::Ipv4{net}, len}.contains(a)) {
      return true;
    }
  }
  return false;
}

bool port_open(const PortRules& rules, std::span<const core::Ipv4> dns, core::Endpoint dst) noexcept {
  if (std::ranges::find(rules.blocked, dst.port) != rules.blocked.end()) {
    return false;
  }
  return !rules.only_allowed || (dst.port == 53 && std::ranges::find(dns, dst.addr) != dns.end()) ||
         std::ranges::any_of(rules.allowed, [&](PortRange r) { return dst.port >= r.first && dst.port <= r.last; });
}

bool packet_open(const PortRules& rules, std::span<const core::Ipv4> dns, std::span<const std::uint8_t> pkt) noexcept {
  const auto dst = core::packet::dst_v4(pkt);
  if (!dst) {
    return false;
  }
  if (const auto port = core::packet::dst_port_v4(pkt)) {
    return port_open(rules, dns, {*dst, *port});
  }
  if (!rules.only_allowed) {
    return true;
  }
  const auto proto = pkt[9];
  // The first fragment names the port; without it the later ones are of no use to anyone.
  const bool later_fragment = ((pkt[6] & 0x1f) | pkt[7]) != 0;
  return proto == core::packet::proto_icmp ||
         (later_fragment && (proto == core::packet::proto_tcp || proto == core::packet::proto_udp));
}

std::optional<core::Endpoint> parse_authority(std::string_view authority) noexcept {
  auto e = core::Endpoint::parse(authority);
  if (!e || e->port == 0) {
    return std::nullopt;
  }
  return e;
}

std::optional<NamedDestination> parse_named_authority(std::string_view authority) {
  const auto colon = authority.rfind(':');
  const auto port = colon == std::string_view::npos ? std::nullopt : core::parse_port(authority.substr(colon + 1));
  if (!port || *port == 0) {
    return std::nullopt;
  }
  auto name = core::ascii_lower(authority.substr(0, colon));
  if (name.ends_with('.')) {
    name.pop_back();
  }
  // Some sites have a name with "_", which is not allowed in names of computers.
  auto plain = name;
  std::ranges::replace(plain, '_', 'x');
  // Something like 127.1 or 0x7f000001 is an address to some programs. Here it is only a name that nobody has.
  if (!core::valid_host_name(plain) || core::Ipv4::parse(name)) {
    return std::nullopt;
  }
  return NamedDestination{std::move(name), *port};
}

}
