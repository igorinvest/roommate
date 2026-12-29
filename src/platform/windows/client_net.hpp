#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "client/platform.hpp"
#include "core/base/lifetime.hpp"
#include "platform/windows/traffic_block.hpp"

namespace roommate::platform::win {

// Undoes what a client that was killed left behind. Windows undoes the rest itself.
void clean_up_after_crash();

class ClientNetwork final : public client::NetworkSettings {
public:
  ~ClientNetwork() override { revert(); }
  core::Status apply(const std::string& ifname, const client::TunnelConfig& cfg) override;
  core::Status update_routes(const std::string& ifname, const std::vector<core::capsule::IpRange>& routes) override;
  std::vector<core::Ipv4> system_dns() override;
  void revert() override;

private:
  core::Status set_routes(const std::vector<core::capsule::IpRange>& ranges);

  // The tunnel's interface.
  std::uint64_t luid_ = 0;
  // Whether it has an IPv6 address. Without one, IPv6 routes are left out.
  bool ipv6_ = false;
  bool dns_rule_ = false;
  std::vector<core::Ipv4> dns_;
  std::vector<core::Prefix> applied_;
  TrafficBlock::What blocked_;
  std::unique_ptr<TrafficBlock> block_;
};

// Ties the client's own sockets to the interface that leads to the server without the tunnel.
class ClientProtect final : public client::SocketProtect {
public:
  core::Status protect_endpoint(core::Ipv4 server) override;
  void protect_socket(core::Socket fd) override;
  void release() override { interface_ = 0; }

private:
  std::uint32_t interface_ = 0;
};

class ClientNetWatch final : public client::NetWatch {
public:
  ~ClientNetWatch() override { stop(); }
  core::Status start(core::Loop& loop, std::function<void()> on_change) override;
  void stop() override;

private:
  void changed();

  core::Loop* loop_ = nullptr;
  void* registration_ = nullptr;
  std::unique_ptr<core::Timer> debounce_;
  std::function<void()> on_change_;
  core::Lifetime lifetime_;
};

}
