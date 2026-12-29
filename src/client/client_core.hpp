#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "client/client.hpp"
#include "client/connection/keepalive.hpp"
#include "client/connection/transport_switch.hpp"
#include "client/connection/ws_client.hpp"
#include "client/device.hpp"
#include "client/dns/dns_relay.hpp"
#include "client/streams/stream_routing.hpp"
#include "core/base/lifetime.hpp"
#include "core/io/loop.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/wire/proto.hpp"

namespace roommate::client {

// Whether a client can be made from these.
bool usable(const ClientSettings& settings);

// What a client that is one of several shares with the others (servers/several_servers.hpp).
struct SharedParts {
  core::Loop& loop;
  // The one stack for the streams of all of them, or null.
  StreamStack* streams = nullptr;
  core::Ipv4 server_ip;
  // The client has ended by itself. It may be destroyed only after this call has returned.
  std::function<void(core::Errc)> ended;
};

// Connects, signs in, sets the device up and connects again when the connection is lost. Owns the parts of
// the client. All of it runs on the thread that calls run(); what other threads call is posted there.
class ClientCore final : public Client {
public:
  ClientCore(ClientSettings settings, Platform platform, ClientCallbacks callbacks,
             std::shared_ptr<core::TrafficShaping> shaping, std::unique_ptr<core::Loop> loop);
  // One of several, all on the thread of the shared loop: start() instead of run(). It leaves the DNS of the device
  // and the TCP connections of the shared stack alone.
  ClientCore(ClientSettings settings, Platform platform, ClientCallbacks callbacks,
             std::shared_ptr<core::TrafficShaping> shaping, SharedParts shared);
  ~ClientCore() override;

  core::Status start();
  // Where new TCP connections can travel as streams now; null when they go as packets.
  core::StreamCarrier* stream_carrier() const noexcept { return streams_.carrier(); }

  core::Status run() override;
  void stop() override;
  void woke() override;
  void select(std::vector<std::string> services) override;

private:
  ClientCore(ClientSettings settings, Platform platform, ClientCallbacks callbacks,
             std::shared_ptr<core::TrafficShaping> shaping, std::unique_ptr<core::Loop> own, core::Loop* loop,
             std::optional<SharedParts> shared);

  enum class Phase : std::uint8_t {
    connecting,
    await_challenge,  // asked to sign in
    await_session,    // sent the proof
    tunnel,           // signed in; also after the connection is lost, until the next attempt
    stopping,         // told to stop, or cannot go on; `result_` says which
    stopped,          // everything is undone
  };
  bool stopping() const noexcept { return phase_ >= Phase::stopping; }

  // Connecting, and connecting again.
  void connect();
  void on_open();
  void on_closed(WsClose why, int detail);
  void reconnect_later();
  void on_network_change();
  void check_connection();
  void on_switched();
  // Signed in, and the device is set up.
  void connected();
  void follow_network_dns();

  // Messages from the server.
  void on_text(std::string_view text);
  bool expected(const core::proto::Message& m) const;
  void on_message(const core::proto::Challenge& m);
  void on_message(const core::proto::SessionInfo& m);
  void on_message(const core::proto::ErrorMessage& m);
  void on_message(const core::proto::Pong& m);
  void on_message(const core::proto::UdpOffer& m);
  void on_message(const core::proto::SwitchTransport& m);
  void on_message(const core::proto::Ways& m);
  void on_message(const core::proto::RouteCatalog& m);
  void on_message(const core::proto::CatalogReply& m);
  bool remember_session(const core::proto::SessionInfo& m);
  // What only a client sends.
  template <typename Other>
  void on_message(const Other&) {}
  void send(const core::proto::Message& m);

  // The device.
  void on_address(const std::vector<core::capsule::AssignedAddress>& addresses);
  void on_routes(std::vector<core::capsule::IpRange> routes);
  void bring_up_when_ready();
  core::Status bring_up();
  std::vector<core::Ipv4> start_dns();
  void bring_down();

  // Packets.
  void on_binary(std::span<const std::uint8_t> bytes);
  void from_device(std::span<const std::uint8_t> pkt);
  void to_device(std::span<const std::uint8_t> pkt);

  // The end.
  void finish(core::Errc result);
  void end_all(bool graceful);
  void shut_down();
  // For calls from outside, which may come on any thread and at any time.
  void post(core::Loop::Task task);

  // Telling the program.
  void log(log::Level level, log::Event e, std::initializer_list<log::LogField> fields);
  void platform_failed(log::Level level, core::Errc e);
  void status(ClientState state, core::Errc error = core::Errc::ok);
  void log_stats_later();

  core::ProtectSocket protector() const;
  WsTarget target() const;
  const std::string& sni() const noexcept { return settings_.sni.empty() ? settings_.server : settings_.sni; }

  ClientSettings settings_;
  Platform platform_;
  ClientCallbacks callbacks_;
  // Null when the loop is shared.
  std::unique_ptr<core::Loop> own_loop_;
  core::Loop* loop_;
  std::optional<SharedParts> shared_;
  core::Lifetime lifetime_;

  Phase phase_ = Phase::connecting;
  core::Errc result_ = core::Errc::ok;

  core::Tunnel tunnel_;
  Device device_;
  DnsRelay dns_relay_;
  Keepalive keepalive_;
  core::Timer retry_;
  core::Timer stats_timer_;
  core::Timer time_limit_;
  // From the start of an attempt until the client is signed in.
  core::Timer attempt_limit_;
  std::unique_ptr<WsClient> ws_;
  // Declared after ws_: the carrier refers to it. Before transports_, whose QUIC calls it when it goes.
  StreamRouting streams_;
  TransportSwitch transports_;

  // What the server gave this client.
  core::Ipv4 server_ip_{};
  std::vector<std::uint8_t> session_id_;
  std::optional<core::Ipv4> address_;
  std::optional<core::Ipv6> address6_;
  std::optional<std::vector<core::capsule::IpRange>> routes_;
  std::vector<core::Ipv4> dns_;
  unsigned mtu_ = 1280;
  std::optional<core::proto::CatalogReply> catalog_;
  std::string catalog_sha_;
  std::string requested_catalog_sha_;

  // The server did not know the last session, and this one is not reported as connected yet.
  bool new_session_ = false;

  // Failed attempts since the last time it worked, and connections lost since the start.
  unsigned attempt_ = 0;
  std::uint64_t reconnects_ = 0;
  // Why the last connection ended.
  WsClose closed_ = WsClose::none;
  int closed_detail_ = 0;
  // What the server said before it closed.
  bool rejected_ = false;
  WsClose refusal_ = WsClose::none;
};

}
