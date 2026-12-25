#define TOML_EXCEPTIONS 0
#include "client/profile/profile.hpp"

#include <toml++/toml.hpp>

#include "core/base/base64.hpp"
#include "core/base/pin.hpp"
#include "core/base/text.hpp"

namespace roommate::client {

namespace {

using Fail = std::unexpected<ProfileError>;

Fail fail(std::string key, ProfileProblem problem) { return Fail(ProfileError{std::move(key), problem, 0}); }

const toml::node* find(const toml::table& t, std::string_view key) { return t.get(key); }

std::expected<std::optional<std::string>, ProfileError> text(const toml::table& t, std::string_view key) {
  const auto* n = find(t, key);
  if (n == nullptr) {
    return std::optional<std::string>{};
  }
  auto v = n->value<std::string>();
  if (!v) {
    return fail(std::string(key), ProfileProblem::wrong_type);
  }
  return v;
}

std::expected<std::optional<std::int64_t>, ProfileError> number(const toml::table& t, std::string_view key,
                                                                std::int64_t min, std::int64_t max) {
  const auto* n = find(t, key);
  if (n == nullptr) {
    return std::optional<std::int64_t>{};
  }
  auto v = n->value<std::int64_t>();
  if (!v || !n->is_integer()) {
    return fail(std::string(key), ProfileProblem::wrong_type);
  }
  if (*v < min || *v > max) {
    return fail(std::string(key), ProfileProblem::out_of_range);
  }
  return v;
}

template <typename T>
std::expected<std::optional<T>, ProfileError> choice(const toml::table& t, std::string_view key,
                                                     std::initializer_list<std::pair<std::string_view, T>> options) {
  auto v = text(t, key);
  if (!v) {
    return std::unexpected(v.error());
  }
  if (!*v) {
    return std::optional<T>{};
  }
  for (const auto& [name, value] : options) {
    if (**v == name) {
      return std::optional<T>{value};
    }
  }
  return fail(std::string(key), ProfileProblem::not_a_choice);
}

std::string toml_quoted(std::string_view s) {
  std::string out = "\"";
  for (char c : s) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
          static constexpr char digits[] = "0123456789ABCDEF";
          out += "\\u00";
          out += digits[(c >> 4) & 15];
          out += digits[c & 15];
        } else {
          out += c;
        }
    }
  }
  return out + "\"";
}

}

namespace {

#define ROOMMATE_TRY(var, expr)          \
  auto var = (expr);                     \
  if (!var) {                            \
    return std::unexpected(var.error()); \
  }

// Errors inside a table name the key as "table.key".
ProfileError in(std::string_view table, ProfileError e) {
  if (!table.empty() && !e.key.empty()) {
    e.key = std::string(table) + "." + e.key;
  }
  return e;
}

std::expected<core::reality::Key, ProfileError> reality_key(const std::optional<std::string>& v, const char* key) {
  if (!v) {
    return fail(key, ProfileProblem::required);
  }
  auto raw = core::base64::decode(*v);
  core::reality::Key k{};
  if (!raw || raw->size() != k.size()) {
    return fail(key, ProfileProblem::bad_format);
  }
  std::copy(raw->begin(), raw->end(), k.begin());
  return k;
}

std::expected<RealityWay, ProfileError> parse_reality(const toml::table& t) {
  ROOMMATE_TRY(server, text(t, "server"));
  ROOMMATE_TRY(port, number(t, "port", 1, 65535));
  ROOMMATE_TRY(sni, text(t, "sni"));
  ROOMMATE_TRY(public_key, text(t, "public_key"));
  ROOMMATE_TRY(short_id, text(t, "short_id"));
  ROOMMATE_TRY(shaping, (choice<bool>(t, "shaping", {{"reality", true}, {"off", false}})));
  RealityWay w;
  w.server = server->value_or("");
  if (w.server.empty()) {
    return fail("server", ProfileProblem::required);
  }
  w.port = static_cast<std::uint16_t>(port->value_or(443));
  w.sni = sni->value_or("");
  if (w.sni.empty()) {
    return fail("sni", ProfileProblem::required);
  }
  ROOMMATE_TRY(key, reality_key(*public_key, "public_key"));
  w.public_key = *key;
  auto id = core::reality::parse_short_id(short_id->value_or(""));
  if (!id) {
    return fail("short_id", ProfileProblem::bad_format);
  }
  w.short_id = *id;
  w.shaping = shaping->value_or(true);
  return w;
}

std::expected<WebSocketWay, ProfileError> parse_websocket(const toml::table& t) {
  ROOMMATE_TRY(server, text(t, "server"));
  ROOMMATE_TRY(port, number(t, "port", 1, 65535));
  ROOMMATE_TRY(sni, text(t, "sni"));
  ROOMMATE_TRY(path, text(t, "path"));
  ROOMMATE_TRY(ca_file, text(t, "ca_file"));
  ROOMMATE_TRY(pin, text(t, "pin"));
  WebSocketWay w;
  w.server = server->value_or("");
  if (w.server.empty()) {
    return fail("server", ProfileProblem::required);
  }
  w.port = static_cast<std::uint16_t>(port->value_or(443));
  w.sni = sni->value_or("");
  w.path = path->value_or("/tunnel");
  if (!core::valid_url_path(w.path)) {
    return fail("path", ProfileProblem::bad_format);
  }
  w.ca_file = ca_file->value_or("");
  w.pin = pin->value_or("");
  if (!w.pin.empty() && !core::valid_pin(w.pin)) {
    return fail("pin", ProfileProblem::bad_format);
  }
  for (const auto& [key, to] : {std::pair{"quic", &w.quic}, std::pair{"quic_offered", &w.quic_offered}}) {
    if (const auto* n = find(t, key)) {
      auto v = n->value<bool>();
      if (!v || !n->is_boolean()) {
        return fail(key, ProfileProblem::wrong_type);
      }
      *to = *v;
    }
  }
  return w;
}

const toml::table* sub(const toml::table& t, std::string_view key, bool& wrong) {
  const auto* n = find(t, key);
  if (n == nullptr) {
    return nullptr;
  }
  wrong = !n->is_table();
  return n->as_table();
}

// The [reality] and [websocket] tables, or why one of them is wrong.
std::optional<ProfileError> read_ways(const toml::table& t, Profile& p) {
  bool wrong = false;
  const auto* reality = sub(t, "reality", wrong);
  if (wrong) {
    return ProfileError{"reality", ProfileProblem::wrong_type, 0};
  }
  const auto* websocket = sub(t, "websocket", wrong);
  if (wrong) {
    return ProfileError{"websocket", ProfileProblem::wrong_type, 0};
  }
  if (reality != nullptr) {
    auto w = parse_reality(*reality);
    if (!w) {
      return in("reality", w.error());
    }
    p.reality = std::move(*w);
  }
  if (websocket != nullptr) {
    auto w = parse_websocket(*websocket);
    if (!w) {
      return in("websocket", w.error());
    }
    p.websocket = std::move(*w);
  }
  return std::nullopt;
}

}

const char* way_name(Way w) { return w == Way::reality ? "reality" : "websocket"; }

std::optional<Way> way_from(std::string_view name) {
  if (name == "reality") {
    return Way::reality;
  }
  if (name == "websocket" || name == "ws") {
    return Way::websocket;
  }
  return std::nullopt;
}

std::vector<Way> Profile::ways() const {
  std::vector<Way> out;
  if (reality) {
    out.push_back(Way::reality);
  }
  if (websocket) {
    out.push_back(Way::websocket);
  }
  return out;
}

Way Profile::chosen() const {
  if (way == Way::reality && reality) {
    return Way::reality;
  }
  if (way == Way::websocket && websocket) {
    return Way::websocket;
  }
  return reality ? Way::reality : Way::websocket;
}

const std::string& Profile::server() const {
  static const std::string none;
  if (chosen() == Way::reality) {
    return reality ? reality->server : none;
  }
  return websocket ? websocket->server : none;
}

std::uint16_t Profile::port() const {
  if (chosen() == Way::reality) {
    return reality ? reality->port : 443;
  }
  return websocket ? websocket->port : 443;
}

std::expected<Profile, ProfileError> parse_profile(std::string_view source) {
  auto parsed = toml::parse(source);
  if (!parsed) {
    return Fail(ProfileError{"", ProfileProblem::syntax, parsed.error().source().begin.line});
  }
  const toml::table& t = parsed.table();
  Profile p;
  if (auto e = read_ways(t, p)) {
    return std::unexpected(*e);
  }
  if (!p.reality && !p.websocket) {
    return fail("reality", ProfileProblem::required);
  }

  ROOMMATE_TRY(way, text(t, "way"));
  if (*way) {
    p.way = way_from(**way);
    if (!p.way) {
      return fail("way", ProfileProblem::not_a_choice);
    }
  }
  ROOMMATE_TRY(token, text(t, "token"));
  ROOMMATE_TRY(secret, text(t, "secret"));
  ROOMMATE_TRY(dns, (choice<bool>(t, "dns", {{"server", true}, {"keep", false}})));
  ROOMMATE_TRY(
      data_path,
      (choice<DataPath>(t, "data_path",
                        {{"auto", DataPath::automatic}, {"packet", DataPath::packet}, {"stream", DataPath::stream}})));
  ROOMMATE_TRY(max_reconnects, number(t, "max_reconnects", 0, 1000000));
  ROOMMATE_TRY(stats_interval, number(t, "stats_interval_s", 0, 86400));
  ROOMMATE_TRY(routing, (choice<Routing>(t, "routing", {{"listed", Routing::listed}, {"full", Routing::full}})));
  ROOMMATE_TRY(interface, text(t, "interface"));
  ROOMMATE_TRY(state_file, text(t, "state_file"));

  p.token = token->value_or("");
  if (p.token.empty()) {
    return fail("token", ProfileProblem::required);
  }
  if (p.token.size() != 32) {
    return fail("token", ProfileProblem::bad_format);
  }
  if (!*secret) {
    return fail("secret", ProfileProblem::required);
  }
  auto raw = core::base64::decode(**secret);
  if (!raw || raw->size() != 32) {
    return fail("secret", ProfileProblem::bad_format);
  }
  p.secret = std::move(*raw);
  p.server_dns = dns->value_or(true);
  p.data_path = data_path->value_or(DataPath::automatic);
  p.max_reconnects = static_cast<unsigned>(max_reconnects->value_or(0));
  p.stats_interval_s = static_cast<unsigned>(stats_interval->value_or(0));
  p.routing = routing->value_or(Routing::listed);
  if (const auto* n = find(t, "services")) {
    const auto* arr = n->as_array();
    if (arr == nullptr) {
      return fail("services", ProfileProblem::wrong_type);
    }
    for (const auto& x : *arr) {
      auto v = x.value<std::string>();
      if (!v || v->empty()) {
        return fail("services", ProfileProblem::wrong_type);
      }
      p.services.push_back(*v);
    }
  }
  p.interface = interface->value_or("");
  p.state_file = state_file->value_or("");
  return p;
}
#undef ROOMMATE_TRY

namespace {

std::string render_ways(const Profile& p) {
  std::string o;
  auto line = [&o](std::string_view key, const std::string& value) {
    o += key;
    o += " = ";
    o += value;
    o += '\n';
  };
  if (const auto& r = p.reality) {
    o += "\n[reality]\n";
    line("server", toml_quoted(r->server));
    if (r->port != 443) {
      line("port", std::to_string(r->port));
    }
    line("sni", toml_quoted(r->sni));
    line("public_key", toml_quoted(core::base64::encode(r->public_key, true)));
    line("short_id", toml_quoted(core::hex_encode(r->short_id)));
    if (!r->shaping) {
      line("shaping", toml_quoted("off"));
    }
  }
  if (const auto& w = p.websocket) {
    o += "\n[websocket]\n";
    line("server", toml_quoted(w->server));
    if (w->port != 443) {
      line("port", std::to_string(w->port));
    }
    if (!w->sni.empty() && w->sni != w->server) {
      line("sni", toml_quoted(w->sni));
    }
    if (w->path != "/tunnel") {
      line("path", toml_quoted(w->path));
    }
    if (!w->pin.empty()) {
      line("pin", toml_quoted(w->pin));
    }
    if (!w->ca_file.empty()) {
      line("ca_file", toml_quoted(w->ca_file));
    }
    if (!w->quic) {
      line("quic", "false");
    }
    if (w->quic_offered) {
      line("quic_offered", "true");
    }
  }
  return o;
}

}

std::string render_profile(const Profile& p) {
  std::string o;
  auto line = [&o](std::string_view key, const std::string& value) {
    o += key;
    o += " = ";
    o += value;
    o += '\n';
  };
  if (p.way && p.ways().size() > 1) {
    line("way", toml_quoted(way_name(*p.way)));
  }
  line("token", toml_quoted(p.token));
  line("secret", toml_quoted(core::base64::encode(p.secret)));
  if (!p.server_dns) {
    line("dns", toml_quoted("keep"));
  }
  line("routing", toml_quoted(p.routing == Routing::listed ? "listed" : "full"));
  if (!p.services.empty()) {
    std::string list = "[";
    for (const auto& s : p.services) {
      list += (list.size() > 1 ? ", " : "") + toml_quoted(s);
    }
    line("services", list + "]");
  }
  if (p.data_path != DataPath::automatic) {
    line("data_path", toml_quoted(p.data_path == DataPath::packet ? "packet" : "stream"));
  }
  if (p.max_reconnects != 0) {
    line("max_reconnects", std::to_string(p.max_reconnects));
  }
  if (p.stats_interval_s != 0) {
    line("stats_interval_s", std::to_string(p.stats_interval_s));
  }
  if (!p.interface.empty()) {
    line("interface", toml_quoted(p.interface));
  }
  if (!p.state_file.empty()) {
    line("state_file", toml_quoted(p.state_file));
  }
  return o + render_ways(p);
}

std::optional<std::string> learned_ways(const core::proto::Ways& told, const Profile& p) {
  Profile out;
  if (const auto& r = told.reality) {
    RealityWay w;
    w.server = !r->host.empty() ? r->host : p.reality ? p.reality->server : p.server();
    w.port = r->port;
    w.sni = r->sni;
    w.shaping = r->shaping;
    const auto raw = core::base64::decode(r->public_key);
    const auto id = core::reality::parse_short_id(r->short_id);
    if (raw && raw->size() == w.public_key.size() && id) {
      std::copy(raw->begin(), raw->end(), w.public_key.begin());
      w.short_id = *id;
      out.reality = std::move(w);
    }
  }
  if (const auto& s = told.websocket) {
    WebSocketWay w;
    w.server = !s->host.empty() ? s->host : p.server();
    w.port = s->port;
    w.path = s->path;
    w.pin = s->pin;
    w.quic_offered = s->quic;
    // The address that works from this device, when the profile has one for the same site.
    if (p.websocket &&
        (s->host.empty() || (p.websocket->sni.empty() ? p.websocket->server : p.websocket->sni) == w.server)) {
      w.server = p.websocket->server;
      w.sni = p.websocket->sni;
    }
    out.websocket = std::move(w);
  }
  auto text = render_ways(out);
  text += std::string("\n[offers]\nstreams = ") + (told.streams ? "true" : "false") +
          "\neverything = " + (told.everything ? "true" : "false") + "\n";
  // Through the reader, so that nothing is kept that could not be used later.
  Profile check = p;
  if (!use_ways(check, text)) {
    return std::nullopt;
  }
  return text;
}

bool use_ways(Profile& p, std::string_view kept) {
  auto parsed = toml::parse(kept);
  if (!parsed) {
    return false;
  }
  Profile w;
  if (read_ways(parsed.table(), w) || w.ways().empty()) {
    return false;
  }
  if (w.websocket && p.websocket) {
    w.websocket->ca_file = p.websocket->ca_file;
    w.websocket->quic = p.websocket->quic;
  }
  if (!p.way) {
    p.way = p.chosen();
  }
  p.reality = std::move(w.reality);
  p.websocket = std::move(w.websocket);
  if (const auto* offers = parsed.table()["offers"].as_table()) {
    p.offers = Profile::Offers{(*offers)["streams"].value_or(false), (*offers)["everything"].value_or(false)};
  }
  return true;
}

ClientSettings settings_from(const Profile& p) {
  ClientSettings s;
  if (p.chosen() == Way::reality && p.reality) {
    const auto& r = *p.reality;
    s.server = r.server;
    s.port = r.port;
    s.sni = r.sni;
    RealityOptions o;
    o.public_key = r.public_key;
    o.short_id = r.short_id;
    s.reality = o;
    s.quic = false;
  } else if (p.websocket) {
    const auto& w = *p.websocket;
    s.server = w.server;
    s.port = w.port;
    s.sni = w.sni.empty() ? w.server : w.sni;
    s.path = w.path;
    s.ca_file = w.ca_file;
    s.pin = w.pin;
    s.quic = w.quic;
  }
  s.token = p.token;
  s.secret = p.secret;
  s.use_server_dns = p.server_dns;
  // Streams whenever the server offers them, unless the profile asks for packets.
  s.stream_data = p.data_path != DataPath::packet;
  s.max_reconnects = p.max_reconnects;
  s.stats_interval_s = p.stats_interval_s;
  s.routing = p.routing;
  s.services = p.services;
  return s;
}

}
