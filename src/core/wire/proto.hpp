#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "core/base/errc.hpp"

namespace roommate::core::proto {

struct Connect {
  std::string token;
  std::optional<std::string> resume_session_id;
};

struct Challenge {
  std::string nonce;
};

struct Auth {
  std::string proof;
};

struct SessionInfo {
  std::string session_id;
  std::vector<std::string> dns;
  std::uint32_t mtu = 1280;
  bool streams = false;
};

struct UdpEndpoint {
  std::string host;
  std::uint16_t port = 443;
};

struct UdpOffer {
  std::vector<UdpEndpoint> endpoints;
  std::string quic_token;
  std::uint64_t token_expiry = 0;
  std::string alpn = "h3";
  // The QUIC connection also carries TCP streams (CONNECT a.b.c.d:port over HTTP/3).
  bool streams = false;
  // The fingerprint of the QUIC certificate (core/base/pin.hpp), when no public authority vouches for
  // it; empty: the client checks it like a browser.
  std::string pin{};
};

struct SwitchTransport {
  std::string to;
  std::uint32_t reason = 0;
};

inline constexpr std::string_view switch_to_ws = "wss";
enum class SwitchReason : std::uint32_t { fallback = 1, resumed = 2 };

inline SwitchTransport to_ws(SwitchReason why) {
  return SwitchTransport{std::string(switch_to_ws), static_cast<std::uint32_t>(why)};
}

struct Ping {
  std::uint64_t id = 0;
  std::string padding;
};

struct Pong {
  std::uint64_t id = 0;
  std::string padding;
};

struct ErrorMessage {
  std::uint32_t code = 0;
};

struct OfferedService {
  std::string id;
  std::string name;
  std::vector<std::string> domains;
  std::vector<std::string> prefixes;
  bool selected = true;
};

struct RouteCatalog {
  std::string version;
  std::string sha256;
};

struct CatalogRequest {
  std::string version;
};

struct CatalogReply {
  std::string version;
  std::vector<OfferedService> services;
};

// What a browser asks the relay for: the sites it may send there. `all`: any site, and there is no list.
struct RelayService {
  std::string id;
  std::string name;
  std::vector<std::string> domains;
};

struct RelaySites {
  bool all = false;
  std::vector<RelayService> services;
};

std::string relay_sites_json(const RelaySites& sites);

struct RouteSelect {
  std::vector<std::string> services;
};

// The ways in the server has now, sent after each login: the client keeps them and chooses. An empty
// host means the address the client already uses.
struct RealityOffer {
  std::string host;
  std::uint16_t port = 443;
  std::string sni;
  std::string public_key;  // base64
  std::string short_id;    // hex
  bool shaping = true;
  bool operator==(const RealityOffer&) const = default;
};

struct WebSocketOffer {
  std::string host;
  std::uint16_t port = 443;
  std::string path;
  // As UdpOffer::pin, for the certificate on this port.
  std::string pin{};
  bool quic = false;  // the server offers QUIC after a login this way
  bool operator==(const WebSocketOffer&) const = default;
};

struct Ways {
  std::optional<RealityOffer> reality;
  std::optional<WebSocketOffer> websocket;
  bool streams = false;     // TCP connections can travel as streams
  bool everything = false;  // carries all traffic; otherwise only the services in its catalog
  bool operator==(const Ways&) const = default;
};

using Message = std::variant<Connect, Challenge, Auth, SessionInfo, UdpOffer, SwitchTransport, Ping, Pong, ErrorMessage,
                             RouteCatalog, CatalogRequest, CatalogReply, RouteSelect, Ways>;

enum class ErrorCode : std::uint32_t {
  session_invalid = 1,
  protocol = 2,
  rate_limited = 3,
  server_busy = 4,
  pool_exhausted = 5,
  too_many_devices = 6,
};

std::string encode(const Message& m);

Result<Message> decode(std::string_view json);

}
