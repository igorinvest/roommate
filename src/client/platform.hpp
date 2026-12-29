#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/io/socket.hpp"
#include "core/wire/capsule.hpp"

// What the client needs from the system it runs on. Each platform (src/platform/) has its own.

namespace roommate::client {

struct TunnelConfig {
  core::Ipv4 address;
  std::uint8_t prefix_len = 32;
  // Set when the server gives IPv6. Without it, IPv6 routes are to be left out; and with all of IPv4 in the
  // tunnel but not all of IPv6, the rest of IPv6 is to be blocked, or it would go around the tunnel.
  std::optional<core::Ipv6> address6;
  unsigned mtu = 1280;
  std::vector<core::Ipv4> dns;
  std::vector<core::capsule::IpRange> routes;
};

class PacketIO {
public:
  virtual ~PacketIO() = default;
  virtual core::Result<int> open(unsigned mtu) = 0;
  virtual void close() = 0;
  virtual std::string name() const = 0;
  virtual long read(int fd, std::span<std::uint8_t> out);
  virtual bool write(int fd, std::span<const std::uint8_t> packet);
};

class PacketFlow {
public:
  using Packets = std::span<const std::span<const std::uint8_t>>;
  using Inbound = std::function<void(Packets)>;

  virtual ~PacketFlow() = default;
  virtual core::Status start(unsigned mtu, Inbound inbound) = 0;
  virtual void write(Packets packets) = 0;
  virtual void stop() = 0;
  virtual std::string name() const = 0;
};

class NetworkSettings {
public:
  virtual ~NetworkSettings() = default;
  virtual core::Status apply(const std::string& ifname, const TunnelConfig& cfg) = 0;
  virtual core::Status update_routes(const std::string& ifname, const std::vector<core::capsule::IpRange>& routes) {
    return core::fail(core::Errc::unsupported);
  }
  // The resolvers of the network this device is on now, without the ones apply() set. Empty when unknown.
  virtual std::vector<core::Ipv4> system_dns() { return {}; }
  // The device moved to another network, which may have replaced the DNS setting apply() made: sets it again.
  virtual core::Status network_changed() { return {}; }
  virtual bool dns_on_loopback() const { return false; }
  virtual void revert() = 0;
};

class SocketProtect {
public:
  virtual ~SocketProtect() = default;
  virtual core::Status protect_endpoint(core::Ipv4 server) = 0;
  virtual void protect_socket(core::Socket fd) {}
  virtual void release() = 0;
  virtual core::Status reprotect(core::Ipv4 server) {
    release();
    return protect_endpoint(server);
  }
};

class NetWatch {
public:
  virtual ~NetWatch() = default;
  virtual core::Status start(core::Loop& loop, std::function<void()> on_change) = 0;
  virtual void stop() = 0;
};

struct Platform {
  std::shared_ptr<PacketIO> packets;
  std::shared_ptr<PacketFlow> flow;
  std::shared_ptr<NetworkSettings> network;
  std::shared_ptr<SocketProtect> protect;
  std::shared_ptr<NetWatch> watch;
};

}
