#include "server/policy/access_rules.hpp"

#include <algorithm>

#include <netinet/in.h>
#include <uv.h>

#include "server/dns/dns_proxy.hpp"
#include "server/sessions/stream_user.hpp"

namespace roommate::server {

namespace {

constexpr std::chrono::seconds own_addresses_max_age{30};

std::vector<core::Ipv4> read_own_addresses() {
  std::vector<core::Ipv4> out;
  uv_interface_address_t* interfaces = nullptr;
  int count = 0;
  if (uv_interface_addresses(&interfaces, &count) != 0) {
    return out;
  }
  for (int i = 0; i < count; ++i) {
    const auto& address = interfaces[i].address.address4;
    if (address.sin_family == AF_INET) {
      out.push_back(core::Ipv4{ntohl(address.sin_addr.s_addr)});
    }
  }
  uv_free_interface_addresses(interfaces, count);
  return out;
}

}

std::optional<core::Ipv4> AccessRules::destination(const StreamUser& s, core::Ipv4 dst) {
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

bool AccessRules::packet(std::span<const std::uint8_t> pkt) const noexcept {
  return packet_open(settings_.ports, settings_.dns, pkt);
}

StreamRefusal AccessRules::stream(const StreamUser& s, core::Endpoint& dst) {
  const auto real = destination(s, dst.addr);
  if (!real) {
    return StreamRefusal::policy;
  }
  dst.addr = *real;
  return reachable(dst);
}

StreamRefusal AccessRules::named_stream(const StreamUser& s, std::string_view name, core::Endpoint dst) {
  if (settings_.routing == RoutingMode::listed && CatalogIndex::service_for(s.selection, name) == nullptr &&
      !s.selection.allowed.contains(dst.addr)) {
    return StreamRefusal::policy;
  }
  return reachable(dst);
}

StreamRefusal AccessRules::reachable(core::Endpoint dst) {
  if (special_v4(dst.addr)) {
    return StreamRefusal::special;
  }
  if (settings_.pool.contains(dst.addr) || placeholder(dst.addr)) {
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

bool AccessRules::own_address(core::Ipv4 a) {
  const auto now = loop_.now();
  if (!own_read_at_ || now - *own_read_at_ > own_addresses_max_age) {
    own_read_at_ = now;
    own_ = read_own_addresses();
  }
  return std::find(own_.begin(), own_.end(), a) != own_.end();
}

}
