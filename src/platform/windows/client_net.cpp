#include "platform/windows/client_net.hpp"

#include <winsock2.h>

#include <windows.h>

#include <ws2tcpip.h>

#include <iphlpapi.h>
#include <netioapi.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

#include "core/io/address.hpp"
#include "platform/common/tunnel_routes.hpp"
#include "platform/windows/dns_policy.hpp"

namespace roommate::platform::win {

using core::Errc;
using core::fail;

namespace {

// Lower than that of other networks, so that programs which choose a DNS server by it take the tunnel's.
constexpr ULONG tunnel_metric = 5;

std::optional<std::uint64_t> luid_of(const std::string& name) {
  NET_LUID luid{};
  const std::wstring wide(name.begin(), name.end());
  return ::ConvertInterfaceAliasToLuid(wide.c_str(), &luid) == NO_ERROR ? std::optional(luid.Value) : std::nullopt;
}

// The tunnel's interface, if there is one now.
std::uint64_t tunnel_luid() { return luid_of("Roommate").value_or(0); }

SOCKADDR_INET system_address(const core::Ip& ip) {
  SOCKADDR_INET out{};
  const auto from = core::Address::from(core::Destination{ip, 0});
  std::memcpy(&out, from.get(), std::min(sizeof(out), static_cast<std::size_t>(from.len)));
  return out;
}

bool worked(DWORD result) { return result == NO_ERROR || result == ERROR_OBJECT_ALREADY_EXISTS; }

bool set_address(std::uint64_t luid, const core::Ip& address) {
  MIB_UNICASTIPADDRESS_ROW row;
  ::InitializeUnicastIpAddressEntry(&row);
  row.InterfaceLuid.Value = luid;
  row.Address = system_address(address);
  row.OnLinkPrefixLength = address.is_v6() ? 128 : 32;
  // Nobody else is on this interface, so there is no need to ask whether the address is taken.
  row.DadState = IpDadStatePreferred;
  return worked(::CreateUnicastIpAddressEntry(&row));
}

bool set_interface(std::uint64_t luid, ADDRESS_FAMILY family, unsigned mtu) {
  MIB_IPINTERFACE_ROW row;
  ::InitializeIpInterfaceEntry(&row);
  row.InterfaceLuid.Value = luid;
  row.Family = family;
  if (::GetIpInterfaceEntry(&row) != NO_ERROR) {
    return false;
  }
  row.SitePrefixLength = 0;  // otherwise the call below refuses its own answer
  row.NlMtu = mtu;
  row.UseAutomaticMetric = FALSE;
  row.Metric = tunnel_metric;
  return ::SetIpInterfaceEntry(&row) == NO_ERROR;
}

MIB_IPFORWARD_ROW2 route(std::uint64_t luid, const core::Prefix& to) {
  MIB_IPFORWARD_ROW2 row;
  ::InitializeIpForwardEntry(&row);
  row.InterfaceLuid.Value = luid;
  row.DestinationPrefix.Prefix = system_address(to.addr);
  row.DestinationPrefix.PrefixLength = to.len;
  row.NextHop.si_family = row.DestinationPrefix.Prefix.si_family;
  row.Metric = 0;
  return row;
}

bool contains(const IP_ADDRESS_PREFIX& network, core::Ipv4 address) {
  const core::Ipv4 start{::ntohl(network.Prefix.Ipv4.sin_addr.s_addr)};
  return core::Ipv4Prefix{start, network.PrefixLength}.contains(address);
}

// The index of the interface that leads to `address`, leaving out the tunnel's.
std::optional<std::uint32_t> interface_to(core::Ipv4 address) {
  MIB_IPFORWARD_TABLE2* table = nullptr;
  if (::GetIpForwardTable2(AF_INET, &table) != NO_ERROR) {
    return std::nullopt;
  }
  const auto tunnel = tunnel_luid();
  std::optional<std::uint32_t> best;
  int best_length = -1;
  ULONG best_metric = std::numeric_limits<ULONG>::max();
  for (ULONG i = 0; i < table->NumEntries; ++i) {
    const auto& r = table->Table[i];
    const int length = r.DestinationPrefix.PrefixLength;
    if (r.InterfaceLuid.Value == tunnel || r.Loopback || length < best_length ||
        !contains(r.DestinationPrefix, address)) {
      continue;
    }
    MIB_IPINTERFACE_ROW link;
    ::InitializeIpInterfaceEntry(&link);
    link.InterfaceLuid = r.InterfaceLuid;
    link.Family = AF_INET;
    if (::GetIpInterfaceEntry(&link) != NO_ERROR || !link.Connected) {
      continue;
    }
    const ULONG metric = r.Metric + link.Metric;
    if (length > best_length || metric < best_metric) {
      best = r.InterfaceIndex;
      best_length = length;
      best_metric = metric;
    }
  }
  ::FreeMibTable(table);
  return best;
}

}

void clean_up_after_crash() { remove_dns_rule(); }

core::Status ClientNetwork::apply(const std::string& ifname, const client::TunnelConfig& cfg) {
  const auto luid = luid_of(ifname);
  if (!luid) {
    return fail(Errc::io);
  }
  luid_ = *luid;
  if (!set_address(luid_, cfg.address) || !set_interface(luid_, AF_INET, cfg.mtu)) {
    return fail(Errc::io);
  }
  // IPv6 may be switched off on this device: then the tunnel carries IPv4 only.
  ipv6_ = cfg.address6 && set_interface(luid_, AF_INET6, cfg.mtu) && set_address(luid_, *cfg.address6);
  dns_ = cfg.dns;
  if (auto s = set_routes(cfg.routes); !s) {
    return s;
  }
  if (!dns_.empty()) {
    dns_rule_ = true;
    if (!set_dns_rule(dns_)) {
      return fail(Errc::io);
    }
  }
  return {};
}

core::Status ClientNetwork::update_routes(const std::string&, const std::vector<core::capsule::IpRange>& routes) {
  return set_routes(routes);
}

core::Status ClientNetwork::set_routes(const std::vector<core::capsule::IpRange>& ranges) {
  auto next = ranges_to_prefixes(ranges);
  if (!ipv6_) {
    std::erase_if(next, [](const core::Prefix& p) { return p.addr.is_v6(); });
  }
  for (const auto& server : dns_) {
    const core::Prefix own = core::Ipv4Prefix{server, 32};
    if (std::find(next.begin(), next.end(), own) == next.end()) {
      next.push_back(own);
    }
  }
  const TrafficBlock::What block{.dns = take_all_ipv4(next) && !dns_.empty(), .ipv6 = leave_ipv6_out(next)};
  // The new block starts before the old one ends, and before the routes change.
  if (block != blocked_) {
    std::unique_ptr<TrafficBlock> started;
    if (block != TrafficBlock::What{}) {
      auto result = TrafficBlock::start(luid_, block);
      if (!result) {
        return fail(result.error());
      }
      started = std::move(*result);
    }
    block_ = std::move(started);
    blocked_ = block;
  }
  for (const auto& p : applied_) {
    if (std::find(next.begin(), next.end(), p) == next.end()) {
      const auto row = route(luid_, p);
      (void)::DeleteIpForwardEntry2(&row);
    }
  }
  for (const auto& p : next) {
    if (std::find(applied_.begin(), applied_.end(), p) == applied_.end()) {
      const auto row = route(luid_, p);
      if (!worked(::CreateIpForwardEntry2(&row))) {
        return fail(Errc::io);
      }
    }
  }
  applied_ = std::move(next);
  return {};
}

std::vector<core::Ipv4> ClientNetwork::system_dns() {
  constexpr ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                          GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME;
  std::vector<std::uint64_t> memory;
  ULONG size = 16384;
  ULONG result = ERROR_BUFFER_OVERFLOW;
  const auto list = [&memory] { return reinterpret_cast<IP_ADAPTER_ADDRESSES*>(memory.data()); };
  for (int i = 0; i < 4 && result == ERROR_BUFFER_OVERFLOW; ++i) {
    memory.resize(size / sizeof(std::uint64_t) + 1);
    result = ::GetAdaptersAddresses(AF_INET, flags, nullptr, list(), &size);
  }
  if (result != NO_ERROR) {
    return {};
  }
  const auto tunnel = tunnel_luid();
  std::vector<core::Ipv4> best;
  ULONG best_metric = std::numeric_limits<ULONG>::max();
  for (const auto* a = list(); a != nullptr; a = a->Next) {
    if (a->Luid.Value == tunnel || a->OperStatus != IfOperStatusUp || a->FirstGatewayAddress == nullptr ||
        a->Ipv4Metric >= best_metric) {
      continue;
    }
    std::vector<core::Ipv4> servers;
    for (const auto* d = a->FirstDnsServerAddress; d != nullptr; d = d->Next) {
      if (d->Address.lpSockaddr->sa_family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(d->Address.lpSockaddr);
        servers.push_back(core::Ipv4{::ntohl(in->sin_addr.s_addr)});
      }
    }
    if (!servers.empty()) {
      best = std::move(servers);
      best_metric = a->Ipv4Metric;
    }
  }
  return best;
}

void ClientNetwork::revert() {
  // The addresses and routes go with the interface.
  if (dns_rule_) {
    remove_dns_rule();
    dns_rule_ = false;
  }
  block_.reset();
  blocked_ = {};
  applied_.clear();
  dns_.clear();
}

core::Status ClientProtect::protect_endpoint(core::Ipv4 server) {
  interface_ = 0;
  if ((server.value >> 24) == 127) {
    return {};
  }
  const auto found = interface_to(server);
  if (!found) {
    return fail(Errc::io);
  }
  interface_ = *found;
  return {};
}

void ClientProtect::protect_socket(core::Socket fd) {
  if (interface_ != 0) {
    // For IPv4 the number goes in the order of the network.
    const DWORD index = ::htonl(interface_);
    ::setsockopt(fd, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<const char*>(&index), sizeof(index));
  }
}

core::Status ClientNetWatch::start(core::Loop& loop, std::function<void()> on_change) {
  stop();
  loop_ = &loop;
  on_change_ = std::move(on_change);
  debounce_ = std::make_unique<core::Timer>(loop);
  HANDLE registration = nullptr;
  const auto result = ::NotifyRouteChange2(
      AF_INET,
      // On a thread of the system's.
      [](void* self, MIB_IPFORWARD_ROW2* row, MIB_NOTIFICATION_TYPE) {
        // A new network brings a new default route. The tunnel has none: see ranges_to_prefixes().
        if (row != nullptr && row->DestinationPrefix.PrefixLength == 0) {
          static_cast<ClientNetWatch*>(self)->changed();
        }
      },
      this, FALSE, &registration);
  if (result != NO_ERROR) {
    debounce_.reset();
    return fail(Errc::io);
  }
  registration_ = registration;
  return {};
}

void ClientNetWatch::changed() {
  loop_->post([this, alive = lifetime_.watch()] {
    if (alive && debounce_) {
      debounce_->start(std::chrono::milliseconds{300}, [this] { on_change_(); });
    }
  });
}

void ClientNetWatch::stop() {
  if (registration_ != nullptr) {
    ::CancelMibChangeNotify2(registration_);  // waits for a call that is under way
    registration_ = nullptr;
  }
  debounce_.reset();
}

}
