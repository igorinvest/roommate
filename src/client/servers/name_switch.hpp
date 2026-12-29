#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>

#include "client/dns/dns_intercept.hpp"
#include "client/servers/order.hpp"
#include "core/base/net.hpp"
#include "core/dns/dns.hpp"
#include "core/io/loop.hpp"
#include "core/io/socket.hpp"
#include "core/wire/packet.hpp"

namespace roommate::client {

// Answers the device's DNS queries while it uses several servers: asks the server that has the name, or the resolver of
// the network the device is on when none has it.
class NameSwitch {
public:
  struct Hooks {
    std::function<Order::Way(std::string_view name)> way;
    // Whether the server carries everything: then its answers are passed on as they are.
    std::function<bool(std::size_t server)> everything;
    // Sends a query from this port to the server's resolver. False when it cannot be sent now.
    std::function<bool(std::size_t server, std::uint16_t port, std::span<const std::uint8_t> query)> ask;
    // The address the device gets for one in a server's answer.
    std::function<core::Ipv4(std::size_t server, core::Ipv4 there)> address;
    std::function<void(std::span<const std::uint8_t> packet)> to_device;
    core::ProtectSocket protect;
  };

  NameSwitch(core::Loop& loop, Hooks hooks);

  // The resolver for names that no server has.
  void set_network_dns(std::optional<core::Ipv4> resolver);
  void query(const core::packet::Udp4& packet);
  // A packet from a server's resolver to one of the ports that asked. False when nobody asked from there.
  bool answer(std::size_t server, const core::packet::Udp4& packet);

private:
  struct Wait {
    std::size_t server = 0;
    core::packet::Udp4 from;  // without what it carried
    core::dns::Query query;
    std::chrono::milliseconds since{};
  };
  void reply(const core::packet::Udp4& to, std::span<const std::uint8_t> answer);
  std::optional<std::uint16_t> free_port();

  core::Loop& loop_;
  Hooks hooks_;
  DnsIntercept direct_;
  std::map<std::uint16_t, Wait> waits_;
  std::uint16_t next_port_;
};

}
