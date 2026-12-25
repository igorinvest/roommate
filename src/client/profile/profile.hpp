#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "client/settings.hpp"
#include "core/reality/reality.hpp"

namespace roommate::client {

// A way in: how the client reaches the server.
enum class Way : std::uint8_t { reality, websocket };

struct RealityWay {
  std::string server;
  std::uint16_t port = 443;
  std::string sni;
  core::reality::Key public_key{};
  core::reality::ShortId short_id{};
  bool shaping = true;
};

struct WebSocketWay {
  std::string server;
  std::uint16_t port = 443;
  std::string sni;  // empty: the server's name
  std::string path = "/tunnel";
  std::string ca_file;
  // Set when the server uses a custom certificate: the fingerprint of the only one to accept.
  std::string pin;
  bool quic = true;           // try QUIC when the server offers it
  bool quic_offered = false;  // the server said that it does
};

// How app traffic travels inside the tunnel: automatic uses streams when the server offers them.
enum class DataPath : std::uint8_t { automatic, packet, stream };

// A client's configuration (client.toml), as the server writes it and the client reads it: who the
// user is, and one way in for the first connection. After that the client uses the ways in the server
// told it about (learned_ways, use_ways); `way` is the user's choice among them.
//
//   way = "reality"            # optional
//   token = "..."
//   secret = "..."
//   routing = "listed"
//   [reality]
//   server = "203.0.113.5"
//   sni = "www.example.com"
//   public_key = "..."
//   short_id = "a1b2"
// or
//   [websocket]
//   server = "vpn.example.com"
//   path = "/tunnel"
//
// Both tables may be there; the first connection then uses `way`, or REALITY.
struct Profile {
  std::optional<RealityWay> reality;
  std::optional<WebSocketWay> websocket;
  std::optional<Way> way;
  std::string token;
  std::vector<std::uint8_t> secret;
  bool server_dns = true;
  Routing routing = Routing::listed;
  std::vector<std::string> services;
  DataPath data_path = DataPath::automatic;
  // What else the server said it offers (use_ways); nothing before it did.
  struct Offers {
    bool streams = false;
    bool everything = false;
  };
  std::optional<Offers> offers;
  unsigned max_reconnects = 0;
  unsigned stats_interval_s = 0;
  std::string interface;
  std::string state_file;

  // The ways in this profile has, REALITY first.
  std::vector<Way> ways() const;
  // `way` if the profile has it, otherwise the first one.
  Way chosen() const;
  // The server's address for the chosen way.
  const std::string& server() const;
  std::uint16_t port() const;
};

enum class ProfileProblem : std::uint8_t {
  syntax,
  required,
  wrong_type,
  out_of_range,
  not_a_choice,
  bad_format,
};

struct ProfileError {
  std::string key;
  ProfileProblem problem = ProfileProblem::syntax;
  std::size_t line = 0;
};

std::expected<Profile, ProfileError> parse_profile(std::string_view text);
std::string render_profile(const Profile& p);

// What the server told about its ways in, as text to keep between connections: the [reality] and
// [websocket] tables of a profile, and [offers]. `p` is the profile in use; it gives the address where the server
// left it out. Nothing when no way in the message can be used.
std::optional<std::string> learned_ways(const core::proto::Ways& told, const Profile& p);
// Puts kept ways in place of the profile's own. The way in use stays chosen while the server has it.
// Settings of this device (ca_file, quic) are kept. False, and no change, when the text is not usable.
bool use_ways(Profile& p, std::string_view kept);

// The client's settings for the chosen way.
ClientSettings settings_from(const Profile& p);

const char* way_name(Way w);                         // "reality" or "websocket"
std::optional<Way> way_from(std::string_view name);  // also takes "ws"

}
