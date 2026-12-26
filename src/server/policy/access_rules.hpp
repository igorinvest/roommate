#pragma once

#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/base/net.hpp"
#include "core/base/ranges.hpp"
#include "core/io/loop.hpp"
#include "server/policy/destination.hpp"
#include "server/settings.hpp"

namespace roommate::server {

class DnsProxy;
struct StreamUser;

// The networks this machine is in directly, and its own addresses, from the text of /proc/net/ipv6_route.
core::RangeSet6 local_networks_v6(const std::string& routes);

// What a client may reach through the VPN. Packets and streams follow the same rules; a stream has more,
// because the server itself opens the connection.
class AccessRules {
public:
  // `settings` must outlive this object.
  AccessRules(const ServerSettings& settings, core::Loop& loop, DnsProxy& dns)
      : settings_(settings), loop_(loop), dns_(dns) {}

  // The address to send to when the client asks for `dst`. In listed mode a placeholder address becomes the
  // real one, and an address that the client's services do not have is refused (nothing is returned).
  std::optional<core::Ip> destination(const StreamUser& s, const core::Ip& dst);
  bool placeholder(const core::Ip& a) const noexcept {
    return a.is_v4() ? settings_.fake_range.contains(a.v4()) : fake_range6.contains(a.v6());
  }

  // Whether the packet, already with its real destination, may leave.
  bool packet(std::span<const std::uint8_t> pkt);
  // The same for a stream. `dst` is what the client asked for, and becomes the address to connect to.
  StreamRefusal stream(const StreamUser& s, core::Destination& dst);
  // The same for a stream asked for by name. `dst` is the address the name was found to have.
  StreamRefusal named_stream(const StreamUser& s, std::string_view name, const core::Destination& dst);

private:
  // The rules that hold whatever the client chose.
  StreamRefusal reachable(const core::Destination& dst);
  // This machine, or with IPv6 one in the same network as it: its neighbours have public addresses too, but may
  // trust each other more than they trust the internet.
  bool own_address(const core::Ip& a);

  const ServerSettings& settings_;
  core::Loop& loop_;
  DnsProxy& dns_;
  // Of this machine, read again when they are old.
  core::IpSet own_;
  std::optional<std::chrono::milliseconds> own_read_at_;
};

}
