#pragma once

#include <chrono>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "server/policy/destination.hpp"
#include "server/settings.hpp"

namespace roommate::server {

class DnsProxy;
struct StreamUser;

// What a client may reach through the VPN. Packets and streams follow the same rules; a stream has more,
// because the server itself opens the connection.
class AccessRules {
public:
  // `settings` must outlive this object.
  AccessRules(const ServerSettings& settings, core::Loop& loop, DnsProxy& dns)
      : settings_(settings), loop_(loop), dns_(dns) {}

  // The address to send to when the client asks for `dst`. In listed mode a placeholder address becomes the
  // real one, and an address that the client's services do not have is refused (nothing is returned).
  std::optional<core::Ipv4> destination(const StreamUser& s, core::Ipv4 dst);
  bool placeholder(core::Ipv4 a) const noexcept { return settings_.fake_range.contains(a); }

  // Whether the packet, already with its real destination, may leave.
  bool packet(std::span<const std::uint8_t> pkt) const noexcept;
  // The same for a stream. `dst` is what the client asked for, and becomes the address to connect to.
  StreamRefusal stream(const StreamUser& s, core::Endpoint& dst);
  // The same for a stream asked for by name. `dst` is the address the name was found to have.
  StreamRefusal named_stream(const StreamUser& s, std::string_view name, core::Endpoint dst);

private:
  // The rules that hold whatever the client chose.
  StreamRefusal reachable(core::Endpoint dst);
  bool own_address(core::Ipv4 a);

  const ServerSettings& settings_;
  core::Loop& loop_;
  DnsProxy& dns_;
  // This machine's addresses, read again when they are old.
  std::vector<core::Ipv4> own_;
  std::optional<std::chrono::milliseconds> own_read_at_;
};

}
