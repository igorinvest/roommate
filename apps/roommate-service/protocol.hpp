#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "client/profile/profile.hpp"

// The messages between the app and the service: one JSON object per line. No message names a file or a program, and
// none gives the profile back.

namespace roommate::service {

// Longer lines end the connection. A choice of services can name every service of a long list.
inline constexpr std::size_t max_request = std::size_t{2} << 20;
inline constexpr std::size_t max_profile = std::size_t{64} << 10;

enum class Command : std::uint8_t {
  watch,           // send the state now and after each change
  connect,         //
  disconnect,      //
  import_profile,  // `profile`: an import link, or the text of a configuration file. It adds a server, or replaces the
                   // profile of a server that is there
  remove_profile,  // that of `server`
  choose,          // `server` is the one the settings, `ask`, `set` and `select` are about from now on
  use,             // turn `server` on or off
  arrange,         // move `server` `by` places down, or up when negative; whether it `takes_over`
  ask,             // ask the server what it offers, with the VPN off
  change,          // the settings that are set
  select,          // turn `services` on or off
  dismiss,         // the user has read why the VPN turned itself off
  log,             // the recent log lines
  confirm,         // `ticket`: an administrator agreed to what another program asked for (Windows)
};

struct Request {
  std::int64_t id = 0;
  Command command = Command::watch;
  std::string profile;
  std::string server;
  int by = 0;
  std::optional<bool> takes_over;
  // ask: also when it was asked a moment ago.
  bool again = false;
  std::optional<client::Routing> routing;
  std::optional<client::DataPath> path;
  std::optional<client::Way> way;
  std::optional<bool> quic;
  std::optional<bool> start_with_computer;
  std::vector<std::string> services;
  bool on = false;
  std::string ticket;
};

struct BadRequest {
  std::int64_t id = 0;
  std::string problem;
};

std::expected<Request, BadRequest> parse_request(std::string_view line);

// Whether it decides where the computer's traffic goes, which only an administrator may do.
bool needs_administrator(Command c);

struct ServerState {
  std::string id;
  std::string name;
  bool on = false;
  bool takes_over = false;
  // Whether it has said what it has; until then its sites do not go to it.
  bool known = false;
  // The user's choice when it is the only one that is on: everything, not chosen services.
  bool everything = false;
  std::string words;  // how it is doing, while the VPN is on
  bool lost = false;

  bool operator==(const ServerState&) const = default;
};

// Everything the app shows but the list of services. Empty text and missing values: nothing to show.
struct State {
  std::string phase;  // no-profile, disconnected, connecting, connected, reconnecting, disconnecting
  // In the order that decides which one gets a site that several of them have.
  std::vector<ServerState> servers;
  int most_on = 0;
  // The rest up to `transport` is about this one of them.
  std::string chosen;
  std::string server;
  std::uint16_t port = 0;
  std::string way;
  std::vector<std::string> ways;
  // The way in the user chose, when the server no longer has it.
  std::string lost_way;
  std::string routing;  // listed or full
  std::string path;     // streams or tunnel
  bool lost_streams = false;
  bool quic = true;
  bool quic_offered = false;
  // Whether the server has said what it offers, and then what.
  bool told = false;
  std::optional<bool> offers_streams;
  std::optional<bool> offers_everything;
  bool start_with_computer = false;
  std::string transport;  // reality, ws or quic, while connected to one server
  std::string problem;    // why it does not connect
  std::string ended;      // why the VPN turned itself off
  bool ended_login = false;
  bool asking = false;
  std::string ask_error;

  bool operator==(const State&) const = default;
};

struct Service {
  std::string id;
  std::string name;
  bool on = false;

  bool operator==(const Service&) const = default;
};

std::string state_event(const State& s);
std::string services_event(const std::vector<Service>& services);
// The app has to get an administrator to confirm its request (Windows). See PermissionCheck.
std::string confirm_event(const std::string& ticket);
std::string ok_reply(std::int64_t id);
std::string error_reply(std::int64_t id, std::string_view problem);
std::string log_reply(std::int64_t id, const std::vector<std::string>& lines);

}
