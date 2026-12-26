#pragma once

#include <initializer_list>
#include <memory>

#include "core/io/loop.hpp"
#include "server/counters.hpp"
#include "server/dns/dns_proxy.hpp"
#include "server/dns/resolver.hpp"
#include "server/packet_path.hpp"
#include "server/policy/access_rules.hpp"
#include "server/policy/routing.hpp"
#include "server/server.hpp"
#include "server/sessions/relay_users.hpp"
#include "server/sessions/sessions.hpp"
#include "server/sessions/transport_switch.hpp"

namespace roommate::server {

class WebSocketFront;
class QuicFront;
class RealityFront;
class RelayFront;
class Logins;

// Owns the parts of the server, starts and stops them, and lets them find each other. All parts run on
// one thread, the one that calls run(); what other threads call is posted there.
class ServerCore final : public Server {
public:
  ServerCore(ServerSettings settings, ServerHooks hooks, std::unique_ptr<core::Loop> loop);
  ~ServerCore() override;

  core::Status run() override;
  void stop() override;
  ServerStats stats() const override;
  void policy_changed() override;
  void reload_certificates() override;
  void users_changed(std::function<void(std::size_t)> done) override;
  void traffic(std::function<void(std::vector<UserTraffic>)> done) override;

  core::Loop& loop() noexcept { return *loop_; }
  const ServerSettings& settings() const noexcept { return settings_; }
  ServerHooks& hooks() noexcept { return hooks_; }
  Counters& counters() noexcept { return counters_; }
  Sessions& sessions() noexcept { return sessions_; }
  DnsProxy& dns() noexcept { return dns_; }
  Routing& routing() noexcept { return routing_; }
  AccessRules& rules() noexcept { return rules_; }
  TransportSwitch& transports() noexcept { return transports_; }
  Logins& logins() noexcept { return *logins_; }
  RelayUsers& relay_users() noexcept { return relay_users_; }
  Resolver& resolver() noexcept { return resolver_; }
  // Whether clients can have IPv6 now: it is switched on, and this machine has it.
  bool ipv6() { return settings_.ipv6 && hooks_.net->ipv6(); }
  // Tells the client its addresses and what to send through the tunnel.
  void send_network(Session& s);
  // Null when QUIC is off.
  QuicFront* quic() noexcept { return quic_.get(); }

  void log(log::Level level, log::Event e, std::initializer_list<log::LogField> fields);

private:
  void load_catalog();
  core::Status start_listeners();
  core::Status start_https();
  core::Status started(const core::Status& s, std::uint16_t port);
  void stop_listeners();
  void shut_down();
  void log_reload(bool ok, std::initializer_list<log::LogField> fields);

  ServerSettings settings_;
  ServerHooks hooks_;
  std::unique_ptr<core::Loop> loop_;
  Counters counters_;
  Sessions sessions_;
  DnsProxy dns_;
  Resolver resolver_;
  Routing routing_;
  AccessRules rules_;
  PacketPath packets_;
  TransportSwitch transports_;
  std::unique_ptr<Logins> logins_;
  RelayUsers relay_users_;
  std::unique_ptr<WebSocketFront> websocket_;
  std::unique_ptr<QuicFront> quic_;
  std::unique_ptr<RealityFront> reality_;
  std::unique_ptr<RelayFront> relay_;
  std::unique_ptr<core::Timer> sweep_;
};

}
