#include "server/policy/access_rules.hpp"

#include <fstream>
#include <sstream>
#include <string>

#include <netinet/in.h>
#include <uv.h>

#include "core/wire/packet.hpp"
#include "server/dns/dns_proxy.hpp"
#include "server/sessions/stream_user.hpp"

namespace roommate::server {

namespace {

template <typename Number>
bool hex(std::string_view digits, Number& out) {
  for (const char c : digits) {
    constexpr std::string_view all = "0123456789abcdef";
    const std::size_t digit = all.find(c);
    if (digit == all.npos) {
      return false;
    }
    out = static_cast<Number>((out << 4) | static_cast<Number>(digit));
  }
  return true;
}

}

core::RangeSet6 local_networks_v6(const std::string& routes) {
  // Wider ones are not networks of neighbours: a tunnel, for example, has the whole internet at its other end.
  constexpr std::uint8_t widest = 32;
  constexpr std::string_view nobody = "00000000000000000000000000000000";
  core::RangeSet6 out;
  std::istringstream lines(routes);
  for (std::string line; std::getline(lines, line);) {
    // Destination, its length, source, its length, next machine on the way.
    std::istringstream words(line);
    std::string to, len, from, from_len, via;
    if (!(words >> to >> len >> from >> from_len >> via) || to.size() != 32 || len.size() != 2 || via != nobody) {
      continue;
    }
    core::Ipv6Prefix p;
    if (!hex(to, p.addr.value) || !hex(len, p.len) || p.len < widest || p.len > 128) {
      continue;
    }
    out.add(p);
  }
  return out;
}

namespace {

constexpr std::chrono::seconds own_addresses_max_age{30};

core::IpSet read_own_addresses() {
  core::IpSet out;
  uv_interface_address_t* interfaces = nullptr;
  int count = 0;
  if (uv_interface_addresses(&interfaces, &count) != 0) {
    return out;
  }
  for (int i = 0; i < count; ++i) {
    const auto& address = interfaces[i].address;
    if (address.address4.sin_family == AF_INET) {
      out.add(core::Ipv4Prefix{core::Ipv4{ntohl(address.address4.sin_addr.s_addr)}, 32});
    } else if (address.address6.sin6_family == AF_INET6) {
      out.add(core::Ipv6Prefix{core::Ipv6::from_bytes(address.address6.sin6_addr.s6_addr), 128});
    }
  }
  uv_free_interface_addresses(interfaces, count);
  if (std::ifstream routes("/proc/net/ipv6_route"); routes) {
    std::stringstream text;
    text << routes.rdbuf();
    out.v6.add(local_networks_v6(text.str()));
  }
  return out;
}

}

std::optional<core::Ip> AccessRules::destination(const StreamUser& s, const core::Ip& dst) {
  if (settings_.routing == RoutingMode::full) {
    return dst;
  }
  if (!placeholder(dst)) {
    return s.selection.allowed.contains(dst) ? std::optional(dst) : std::nullopt;
  }
  const auto hit = dns_.real_for(s.user_id, dst);
  if (!hit || !CatalogIndex::selects(s.selection, *hit->service)) {
    return std::nullopt;
  }
  return hit->real;
}

bool AccessRules::packet(std::span<const std::uint8_t> pkt) {
  // The firewall has the same rules for private networks, but it does not know the neighbours.
  if (const auto dst = core::packet::dst(pkt); dst && dst->is_v6() && (special_v6(dst->v6()) || own_address(*dst))) {
    return false;
  }
  return packet_open(settings_.ports, settings_.dns, pkt);
}

StreamRefusal AccessRules::stream(const StreamUser& s, core::Destination& dst) {
  const auto real = destination(s, dst.addr);
  if (!real) {
    return StreamRefusal::policy;
  }
  dst.addr = *real;
  return reachable(dst);
}

StreamRefusal AccessRules::named_stream(const StreamUser& s, std::string_view name, const core::Destination& dst) {
  if (settings_.routing == RoutingMode::listed && CatalogIndex::service_for(s.selection, name) == nullptr &&
      !s.selection.allowed.contains(dst.addr)) {
    return StreamRefusal::policy;
  }
  return reachable(dst);
}

StreamRefusal AccessRules::reachable(const core::Destination& dst) {
  if (special(dst.addr)) {
    return StreamRefusal::special;
  }
  if ((dst.addr.is_v4() && settings_.pool.contains(dst.addr.v4())) || placeholder(dst.addr)) {
    return StreamRefusal::pool;
  }
  if (own_address(dst.addr)) {
    return StreamRefusal::own;
  }
  if (!port_open(settings_.ports, settings_.dns, dst)) {
    return StreamRefusal::port;
  }
  return StreamRefusal::none;
}

bool AccessRules::own_address(const core::Ip& a) {
  const auto now = loop_.now();
  if (!own_read_at_ || now - *own_read_at_ > own_addresses_max_age) {
    own_read_at_ = now;
    own_ = read_own_addresses();
  }
  return own_.contains(a);
}

}
