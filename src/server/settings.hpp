#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/base/net.hpp"
#include "core/reality/reality.hpp"
#include "core/wire/auth.hpp"
#include "core/wire/capsule.hpp"
#include "core/wire/proto.hpp"
#include "server/policy/destination.hpp"

// What the server is told to do.

namespace roommate::server {

// Private IPv6 ranges inside the tunnel, where nothing else is: the clients' addresses, and the placeholders for
// listed names. An address in them ends in the IPv4 address, or the number, it belongs to.
inline constexpr core::Ipv6Prefix pool6{core::Ipv6{core::uint128{0xfd726f6f6d6d6174} << 64}, 64};
inline constexpr core::Ipv6Prefix fake_range6{core::Ipv6{core::uint128{0xfd726f6f6d6d6175} << 64}, 64};
// The IPv6 address of the client that has this IPv4 address, and the other way round.
constexpr core::Ipv6 address6(core::Ipv4 a) noexcept { return core::Ipv6{pool6.addr.value | a.value}; }
constexpr core::Ipv4 address4(core::Ipv6 a) noexcept { return core::Ipv4{static_cast<std::uint32_t>(a.value)}; }

// Smaller packets are not allowed in IPv6.
inline constexpr unsigned min_mtu6 = 1280;

enum class RoutingMode : std::uint8_t { full, listed };

struct QuicEndpoint {
  std::string host;
  std::uint16_t port = 443;
  bool operator==(const QuicEndpoint&) const = default;
};

struct QuicSettings {
  core::Endpoint listen{core::Ipv4{0}, 443};
  std::string cert_file;
  std::string key_file;
  std::string pin;  // sent with the offer; see proto::UdpOffer
  std::vector<QuicEndpoint> advertise;
  unsigned token_lifetime_s = 60;
  unsigned idle_timeout_s = 30;
  unsigned retry_min_s = 30;
  unsigned retry_max_s = 1800;
  unsigned probe_timeout_s = 10;
  bool operator==(const QuicSettings&) const = default;
};

struct RealitySettings {
  core::Endpoint listen{core::Ipv4{0}, 443};
  std::string target_host;
  std::uint16_t target_port = 443;
  core::reality::Key private_key{};
  std::vector<std::string> server_names;
  std::vector<core::reality::ShortId> short_ids;
  unsigned max_time_diff_s = 120;
  unsigned hello_timeout_ms = 10000;
  unsigned handshake_timeout_ms = 15000;
  std::string congestion = "bbr";
  std::uint64_t control_type = core::capsule::default_control_type;
  bool operator==(const RealitySettings&) const = default;
};

struct TlsFiles {
  std::string cert_file;
  std::string key_file;
  bool operator==(const TlsFiles&) const = default;
};

struct WebSocketSettings {
  core::Endpoint listen{core::Ipv4{0x7f000001}, 8080};
  // Non-empty: the WS front listens on this Unix socket instead. Its small fixed buffer keeps the
  // backlog from piling up between the web server and us, where the tunnel could not go first.
  std::string unix_path;
  std::string path = "/tunnel";
  // Set: the WS front does TLS itself on `listen`, with no web server in front of it.
  std::optional<TlsFiles> tls;
  std::string congestion = "bbr";
  unsigned idle_timeout_s = 120;
  bool operator==(const WebSocketSettings&) const = default;
};

// The relay: an HTTPS proxy for browsers. When WebSocket does TLS itself, both have the same address and certificate.
struct RelaySettings {
  core::Endpoint listen{core::Ipv4{0}, 443};
  TlsFiles tls;
  core::auth::RelayServerKey key{};
  // The one name for which a browser without a key is asked for it; see auth::relay_sign_in_host.
  std::string sign_in_host;
  std::string congestion = "bbr";
  bool operator==(const RelaySettings&) const = default;
};

// TCP streams: CONNECT host:port over HTTP/2 inside the tunnel; the server opens the socket.
struct StreamSettings {
  bool enabled = true;
  unsigned max_streams = 256;   // open at once, per session
  unsigned connect_rate = 100;  // new streams per second, per session (burst of the same size)
  unsigned connect_timeout_ms = 10000;
  unsigned idle_timeout_s = 1800;
  bool operator==(const StreamSettings&) const = default;
};

struct ServerSettings {
  std::string tun_name = "roommated0";
  core::Ipv4Prefix pool{};
  unsigned mtu = 1280;
  // Whether clients get IPv6 through the VPN, when this machine has it.
  bool ipv6 = false;
  std::vector<core::Ipv4> dns;
  std::optional<WebSocketSettings> websocket;
  unsigned max_backpressure = 4 * 1024 * 1024;
  unsigned max_message = 1024 * 1024;
  std::uint64_t padding_type = core::capsule::default_padding_type;
  std::vector<core::capsule::IpRange> routes;
  std::optional<QuicSettings> quic;
  std::optional<RealitySettings> reality;
  std::optional<RelaySettings> relay;
  unsigned resume_window_s = 120;
  unsigned max_devices = 10;  // sessions of one user at once
  RoutingMode routing = RoutingMode::full;
  PortRules ports;
  core::Ipv4Prefix fake_range{core::Ipv4{0xc6120000u}, 15};
  unsigned fake_idle_s = 86400;
  std::optional<core::Ipv4> resolver;
  unsigned dns_timeout_ms = 3000;
  StreamSettings streams;
  // Told to each client after login, so that it can choose; unset: nothing is told.
  std::optional<core::proto::Ways> ways;

  // The server's own address inside the tunnel.
  core::Ipv4 gateway() const noexcept { return core::Ipv4{pool.network().value + 1}; }
  bool operator==(const ServerSettings&) const = default;
};

enum class SettingsProblem : std::uint8_t {
  tun_name,
  pool,
  mtu,
  mtu_for_ipv6,
  websocket_path,
  websocket_tls_on_unix_socket,
  websocket_and_reality_share_a_port,
  relay_and_reality_share_a_port,
  fake_range,
  fake_range_overlaps_pool,
  no_way_in,
};

// The checks Server::create makes, for tools that want to report a bad setting before starting.
std::optional<SettingsProblem> check(const ServerSettings& settings);

}
