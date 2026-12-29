#include "protocol.hpp"

#include <array>
#include <utility>

#include <glaze/glaze.hpp>

namespace roommate::service {

namespace wire {

struct Request {
  std::int64_t id = 0;
  std::string request;
  std::optional<std::string> profile;
  std::optional<std::string> server;
  std::optional<int> by;
  std::optional<bool> takes_over;
  std::optional<bool> again;
  std::optional<std::string> routing;
  std::optional<std::string> path;
  std::optional<std::string> way;
  std::optional<bool> quic;
  std::optional<bool> start_with_computer;
  std::optional<std::vector<std::string>> services;
  std::optional<bool> on;
  std::optional<std::string> ticket;
};

struct StateEvent {
  std::string event = "state";
  State state;
};

struct ServicesEvent {
  std::string event = "services";
  std::vector<Service> services;
};

struct ConfirmEvent {
  std::string event = "confirm";
  std::string ticket;
};

struct Reply {
  std::int64_t id = 0;
  bool ok = true;
  std::optional<std::string> error;
  std::optional<std::vector<std::string>> log;
};

}

namespace {

constexpr glz::opts read_opts{.null_terminated = false, .error_on_unknown_keys = true};

constexpr std::array<std::pair<std::string_view, Command>, 14> commands{{
    {"watch", Command::watch},
    {"connect", Command::connect},
    {"disconnect", Command::disconnect},
    {"import", Command::import_profile},
    {"remove_profile", Command::remove_profile},
    {"choose", Command::choose},
    {"use", Command::use},
    {"arrange", Command::arrange},
    {"ask", Command::ask},
    {"set", Command::change},
    {"select", Command::select},
    {"dismiss", Command::dismiss},
    {"log", Command::log},
    {"confirm", Command::confirm},
}};

std::optional<Command> command_from(std::string_view name) {
  for (const auto& [text, command] : commands) {
    if (text == name) {
      return command;
    }
  }
  return std::nullopt;
}

// Puts the value called `name` into `out`. False when there is a name but no such value.
template <typename T, std::size_t N>
bool choice(const std::optional<std::string>& name, const std::array<std::pair<std::string_view, T>, N>& values,
            std::optional<T>& out) {
  if (!name) {
    return true;
  }
  for (const auto& [text, value] : values) {
    if (text == *name) {
      out = value;
      return true;
    }
  }
  return false;
}

constexpr std::array<std::pair<std::string_view, client::Routing>, 2> routings{
    {{"listed", client::Routing::listed}, {"full", client::Routing::full}}};
constexpr std::array<std::pair<std::string_view, client::DataPath>, 2> paths{
    {{"streams", client::DataPath::stream}, {"tunnel", client::DataPath::packet}}};
constexpr std::array<std::pair<std::string_view, client::Way>, 2> ways{
    {{"reality", client::Way::reality}, {"websocket", client::Way::websocket}}};

template <typename T>
std::string to_json(const T& value) {
  std::string out;
  (void)glz::write_json(value, out);
  return out;
}

}

std::expected<Request, BadRequest> parse_request(std::string_view line) {
  wire::Request in;
  if (line.size() > max_request || glz::read<read_opts>(in, line)) {
    return std::unexpected(BadRequest{0, "not a request"});
  }
  const auto bad = [&in](std::string problem) { return std::unexpected(BadRequest{in.id, std::move(problem)}); };
  const auto command = command_from(in.request);
  if (!command) {
    return bad("unknown request");
  }
  Request out;
  out.id = in.id;
  out.command = *command;
  if (!choice(in.routing, routings, out.routing) || !choice(in.path, paths, out.path) ||
      !choice(in.way, ways, out.way)) {
    return bad("not one of the allowed values");
  }
  out.quic = in.quic;
  out.start_with_computer = in.start_with_computer;
  out.again = in.again.value_or(false);
  if (out.command == Command::import_profile) {
    if (!in.profile || in.profile->empty()) {
      return bad("there is no profile in the request");
    }
    if (in.profile->size() > max_profile) {
      return bad("the profile is too long");
    }
    out.profile = std::move(*in.profile);
  }
  if (out.command == Command::remove_profile || out.command == Command::choose || out.command == Command::use ||
      out.command == Command::arrange) {
    if (!in.server) {
      return bad("there is no server in the request");
    }
    if (out.command == Command::use && !in.on) {
      return bad("on or off is not in the request");
    }
    out.server = std::move(*in.server);
    out.by = in.by.value_or(0);
    out.takes_over = in.takes_over;
    out.on = in.on.value_or(false);
  }
  if (out.command == Command::select) {
    if (!in.services || in.services->empty() || !in.on) {
      return bad("there are no services in the request");
    }
    out.services = std::move(*in.services);
    out.on = *in.on;
  }
  if (out.command == Command::confirm) {
    if (!in.ticket) {
      return bad("there is no ticket in the request");
    }
    out.ticket = std::move(*in.ticket);
  }
  return out;
}

bool needs_administrator(Command c) { return c == Command::import_profile || c == Command::remove_profile; }

std::string state_event(const State& s) { return to_json(wire::StateEvent{.state = s}); }

std::string services_event(const std::vector<Service>& services) {
  return to_json(wire::ServicesEvent{.services = services});
}

std::string confirm_event(const std::string& ticket) { return to_json(wire::ConfirmEvent{.ticket = ticket}); }

std::string ok_reply(std::int64_t id) { return to_json(wire::Reply{.id = id, .ok = true, .error = {}, .log = {}}); }

std::string error_reply(std::int64_t id, std::string_view problem) {
  return to_json(wire::Reply{.id = id, .ok = false, .error = std::string(problem), .log = {}});
}

std::string log_reply(std::int64_t id, const std::vector<std::string>& lines) {
  return to_json(wire::Reply{.id = id, .ok = true, .error = {}, .log = lines});
}

}
