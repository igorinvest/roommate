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

bool special_v6(core::Ipv6 a) noexcept {
  constexpr auto net = [](std::uint32_t first, std::uint8_t len) {
    return core::Ipv6Prefix{core::Ipv6{core::uint128{first} << 96}, len};
  };
  static constexpr core::Ipv6Prefix internet = net(0x20000000u, 3);
  static constexpr std::array blocked = {
      net(0x20010000u, 23),  // 2001::/23 IETF protocol assignments; Teredo is in it
      net(0x20010db8u, 32),  // 2001:db8::/32 documentation
      net(0x20020000u, 16),  // 2002::/16 6to4
      net(0x3fff0000u, 20),  // 3fff::/20 documentation
  };
  return !internet.contains(a) || std::ranges::any_of(blocked, [&](const auto& p) { return p.contains(a); });
}

bool special(const core::Ip& a) noexcept { return a.is_v4() ? special_v4(a.v4()) : special_v6(a.v6()); }

bool port_open(const PortRules& rules, std::span<const core::Ipv4> dns, const core::Destination& dst) noexcept {
  if (std::ranges::find(rules.blocked, dst.port) != rules.blocked.end()) {
    return false;
  }
  return !rules.only_allowed || (dst.port == 53 && dst.addr.is_v4() && std::ranges::find(dns, dst.addr.v4()) != dns.end()) ||
         std::ranges::any_of(rules.allowed, [&](PortRange r) { return dst.port >= r.first && dst.port <= r.last; });
}

namespace {

bool packet_open_v6(const PortRules& rules, core::Ipv6 dst, std::span<const std::uint8_t> pkt) noexcept {
  const auto payload = core::packet::payload_v6(pkt);
  if (!payload) {
    return false;
  }
  const bool ports = payload->protocol == core::packet::proto_tcp || payload->protocol == core::packet::proto_udp;
  if (payload->later_fragment) {
    return ports || !rules.only_allowed;
  }
  if (ports) {
    return pkt.size() >= payload->at + 4 &&
           port_open(rules, {}, {dst, static_cast<std::uint16_t>((pkt[payload->at + 2] << 8) | pkt[payload->at + 3])});
  }
  if (payload->protocol == core::packet::proto_icmp6) {
    // Errors and ping. The others are for the local network: they can change where a machine sends its packets.
    const auto type = pkt.size() > payload->at ? pkt[payload->at] : std::uint8_t{0};
    return (type >= 1 && type <= 4) || type == 128 || type == 129;
  }
  return !rules.only_allowed;
}

}

bool packet_open(const PortRules& rules, std::span<const core::Ipv4> dns, std::span<const std::uint8_t> pkt) noexcept {
  const auto dst = core::packet::dst(pkt);
  if (!dst) {
    return false;
  }
  if (dst->is_v6()) {
    return packet_open_v6(rules, dst->v6(), pkt);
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

std::optional<core::Destination> parse_authority(std::string_view authority) noexcept {
  auto e = core::Destination::parse(authority);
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
