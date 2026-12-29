#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "client/dns/dns_intercept.hpp"
#include "core/base/net.hpp"
#include "core/io/address.hpp"
#include "core/io/loop.hpp"
#include "core/io/socket.hpp"
#include "core/io/udp.hpp"
#include "core/wire/proto.hpp"

namespace roommate::client {

std::optional<std::vector<std::string>> chosen_names(const std::optional<core::proto::CatalogReply>& catalog,
                                                     const std::vector<std::string>& services);

class DnsRelay {
public:
  struct Hooks {
    core::ProtectSocket protect;
    std::function<bool()> tunnel_up;
    std::function<bool(std::span<const std::uint8_t>)> to_tunnel;
    std::function<void(std::span<const std::uint8_t>)> to_tun;
  };

  DnsRelay(core::Loop& loop, Hooks hooks);
  ~DnsRelay();
  DnsRelay(const DnsRelay&) = delete;
  DnsRelay& operator=(const DnsRelay&) = delete;

  void start(core::Ipv4 address, core::Ipv4 server_dns);
  void intercept(std::optional<core::Ipv4> system_dns);
  // The resolver for names outside the chosen services, after a change of network. True when it is another one.
  bool set_system_dns(core::Ipv4 system_dns);
  bool listen();
  void set_names(std::optional<std::vector<std::string>> names);
  bool from_tun(std::span<const std::uint8_t> packet);
  bool from_tunnel(std::span<const std::uint8_t> packet);
  void stop();
  bool intercepting() const noexcept { return intercept_ != nullptr; }

private:
  struct Wait {
    core::Address from;
    std::chrono::milliseconds since{};
  };

  void from_listener(std::span<const std::uint8_t> query, const core::Address& from);

  core::Loop& loop_;
  Hooks hooks_;
  std::optional<core::Ipv4> address_;
  core::Ipv4 server_dns_{};
  std::unique_ptr<DnsIntercept> intercept_;
  std::unique_ptr<core::UdpSocket> listener_;
  std::map<std::uint16_t, Wait> waits_;
  std::uint16_t next_port_ = 49152;
};

}
