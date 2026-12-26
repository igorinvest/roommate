#include "commands/users_cli.hpp"

#include "machine/certificate.hpp"

#include "admin/words.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "client/profile/import_link.hpp"
#include "client/profile/profile.hpp"
#include "commands/json_out.hpp"
#include "config/config.hpp"
#include "config/edit_lock.hpp"
#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "core/reality/reality.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "machine/ports.hpp"
#include "machine/relay.hpp"
#include "service/control.hpp"

namespace roommated {

namespace {

using roommate::app::exit_config;
using roommate::app::exit_ok;
using roommate::app::exit_runtime;
using roommate::app::exit_usage;

int usage() {
  std::fprintf(stderr,
               "usage: roommated [-c CONFIG] user list\n"
               "       roommated [-c CONFIG] user add NAME [--server HOST] [--via reality|ws]\n"
               "       roommated [-c CONFIG] user config NAME [--server HOST] [--via reality|ws]\n"
               "       roommated [-c CONFIG] user link NAME [--server HOST] [--via reality|ws]\n"
               "       roommated [-c CONFIG] user relay NAME\n"
               "       roommated [-c CONFIG] user remove NAME\n"
               "       roommated [-c CONFIG] user enable|disable NAME\n"
               "Each takes --json: one JSON object on stdout, for programs.\n");
  return exit_usage;
}

}

std::string render_users(const std::vector<User>& users) {
  std::ostringstream o;
  for (const auto& u : users) {
    o << "[[user]]\n";
    o << "id = \"" << u.id << "\"\n";
    o << "secret = \"" << roommate::core::base64::encode(u.secret) << "\"\n";
    o << "tokens = [";
    for (std::size_t i = 0; i < u.tokens.size(); ++i) {
      o << (i ? ", " : "") << "\"" << u.tokens[i] << "\"";
    }
    o << "]\n";
    if (!u.enabled) {
      o << "enabled = false\n";
    }
    o << "\n";
  }
  return o.str();
}

// The part of an import link that the browser extension reads. Every value is of letters, digits, '-', '_' and '.'.
std::string browser_part(const roommate::admin::UserRelayDoc& r) {
  return "[browser]\nserver = \"" + r.server + "\"\nport = " + std::to_string(r.port) + "\nuser = \"" + r.user +
         "\"\npassword = \"" + r.password + "\"\nsign_in_host = \"" + r.sign_in_host + "\"\n";
}

std::expected<std::string, AppError> client_config(const DaemonConfig& cfg, const User& u,
                                                   const std::string& server_arg, Via via) {
  const auto& set = cfg.server;
  if (via == Via::reality && !set.reality) {
    return std::unexpected(AppError{"", "", "REALITY is not enabled in the configuration ([reality] enabled = true)"});
  }
  if (via == Via::ws && !set.websocket) {
    return std::unexpected(
        AppError{"", "", "WebSocket is not enabled in the configuration ([websocket] enabled = true)"});
  }
  // One way in, for the first connection: REALITY when it is on, unless --via says otherwise.
  const bool reality = set.reality && via != Via::ws;
  const bool websocket = set.websocket && !reality;
  roommate::client::Profile p;
  if (reality) {
    const auto& r = *set.reality;
    roommate::client::RealityWay w;
    w.server = server_arg;
    if (w.server.empty() && r.listen.addr.value != 0) {
      w.server = r.listen.addr.str();
    }
    if (w.server.empty()) {
      return std::unexpected(AppError{"", "", "the server address is not known; pass --server HOST"});
    }
    w.port = *device_ports(cfg).reality;
    w.sni = r.server_names.front();
    w.public_key = roommate::core::reality::public_key(r.private_key);
    w.short_id = r.short_ids.front();
    w.shaping = cfg.reality_shaping;
    p.reality = std::move(w);
  }
  if (websocket) {
    const auto& ws = *set.websocket;
    roommate::client::WebSocketWay w;
    w.server = server_arg.empty() ? cfg.domain : server_arg;
    if (w.server.empty()) {
      return std::unexpected(
          AppError{"", "", "the server name is not known; set [websocket] domain or pass --server HOST"});
    }
    w.port = *device_ports(cfg).websocket;
    w.sni = cfg.domain.empty() ? w.server : cfg.domain;
    w.path = ws.path;
    w.pin = cfg.websocket_pin;
    p.websocket = std::move(w);
  }
  p.token = u.tokens.front();
  p.secret = u.secret;
  p.routing = cfg.listed() ? roommate::client::Routing::listed : roommate::client::Routing::full;
  return roommate::client::render_profile(p);
}

roommate::core::proto::Ways offered_ways(const DaemonConfig& cfg) {
  roommate::core::proto::Ways out;
  const auto ports = device_ports(cfg);
  if (const auto& r = cfg.server.reality) {
    // The host stays empty: the server may not know its public address, and the client has one.
    out.reality = roommate::core::proto::RealityOffer{
        "",
        *ports.reality,
        r->server_names.front(),
        roommate::core::base64::encode(roommate::core::reality::public_key(r->private_key), true),
        roommate::core::hex_encode(r->short_ids.front()),
        cfg.reality_shaping};
  }
  // Behind a web server, clients need the site's name to get to it: without one there is no such way.
  if (const auto& w = cfg.server.websocket; w && (w->tls || !cfg.domain.empty())) {
    out.websocket = roommate::core::proto::WebSocketOffer{cfg.domain, *ports.websocket, w->path, cfg.websocket_pin,
                                                          cfg.server.quic.has_value()};
  }
  out.streams = cfg.server.streams.enabled;
  out.everything = !cfg.listed();
  return out;
}

bool links_break(const DaemonConfig& before, const DaemonConfig& after) {
  User anyone;
  anyone.tokens = {"token"};
  anyone.secret.resize(32);
  // Where traffic goes is in links too, as what a new device starts with. It breaks none.
  const auto link = [&](DaemonConfig cfg, Via via) {
    cfg.server.routing = roommate::server::RoutingMode::listed;
    return client_config(cfg, anyone, "server", via);
  };
  const auto& was = before.server;
  // Links are for REALITY when it is on.
  const auto via = was.reality ? Via::reality : Via::ws;
  // Behind a web server, WebSocket without a domain never worked, so there are no such links.
  if (!was.reality && (!was.websocket || (!was.websocket->tls && before.domain.empty()))) {
    return false;
  }
  const auto now = link(after, via);
  const auto old = link(before, via);
  const auto file = [](const DaemonConfig& c) {
    return c.server.websocket && c.server.websocket->tls ? c.server.websocket->tls->cert_file : "";
  };
  return !now || !old || *now != *old || (via == Via::ws && file(before) != file(after));
}

User make_user(const std::string& name) {
  User u;
  u.id = name;
  u.secret.resize(32);
  roommate::core::crypto::random_bytes(u.secret);
  std::array<std::uint8_t, 24> tok{};
  roommate::core::crypto::random_bytes(tok);
  u.tokens.push_back(roommate::core::base64::encode(tok, true));
  return u;
}

namespace user_docs {
using roommate::admin::UserAddedDoc;
using roommate::admin::UserChangedDoc;
using roommate::admin::UserDoc;
using roommate::admin::UserEdit;
using roommate::admin::UserListDoc;
using roommate::admin::UserProfileDoc;
using roommate::admin::UserRelayDoc;

const char* edit_name(UserEdit e) {
  switch (e) {
    case UserEdit::removed:
      return "removed";
    case UserEdit::enabled:
      return "enabled";
    case UserEdit::disabled:
      return "disabled";
  }
  return "";
}
}

int users_command(const std::filesystem::path& config_path, int argc, char** argv) {
  using namespace user_docs;
  const bool as_json = json::take_flag(argc, argv);
  if (argc < 1) {
    return usage();
  }
  const std::string cmd = argv[0];
  std::string name;
  std::string server;
  Via via = Via::any;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--server" && i + 1 < argc) {
      server = argv[++i];
    } else if (a == "--via" && i + 1 < argc) {
      const std::string v = argv[++i];
      if (v != "reality" && v != "ws") {
        return usage();
      }
      via = v == "reality" ? Via::reality : Via::ws;
    } else if (name.empty() && !a.empty() && a[0] != '-') {
      name = a;
    } else {
      return usage();
    }
  }
  auto fail = [&](std::string message, int code) {
    if (as_json) {
      return json::fail("", std::move(message), code);
    }
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return code;
  };
  auto fail_app = [&](const AppError& e, int code) {
    if (as_json) {
      return json::fail(e, code);
    }
    roommate::app::report(e);
    return code;
  };
  if (cmd != "list" && !roommate::admin::valid_user_name(name)) {
    return fail("NAME must be " + std::string(roommate::admin::user_name_rule), exit_usage);
  }
  const bool edits = cmd == "add" || cmd == "remove" || cmd == "enable" || cmd == "disable";
  std::optional<EditLock> lock;
  if (edits) {
    auto locked = lock_edits(config_path);
    if (!locked) {
      return fail(locked.error(), exit_runtime);
    }
    lock = std::move(*locked);
  }

  auto loaded = load_config(config_path);
  if (!loaded) {
    return fail_app(loaded.error(), exit_config);
  }
  DaemonConfig& cfg = *loaded;
  if (cmd == "add" || cmd == "config" || cmd == "link") {
    if (auto problem = prepare_certificates(cfg)) {
      return fail_app(*problem, exit_runtime);
    }
  }
  std::vector<User> users;
  if (std::filesystem::exists(cfg.users)) {
    auto loaded_users = load_users(cfg.users);
    if (!loaded_users) {
      return fail_app(loaded_users.error(), exit_config);
    }
    users = std::move(*loaded_users);
  }
  auto it = std::find_if(users.begin(), users.end(), [&](const User& u) { return u.id == name; });

  if (cmd == "list") {
    if (as_json) {
      UserListDoc doc;
      for (const auto& u : users) {
        doc.users.push_back({u.id, u.enabled});
      }
      json::print(doc);
      return exit_ok;
    }
    for (const auto& u : users) {
      std::printf("%s\t%s\n", u.id.c_str(), u.enabled ? "enabled" : "disabled");
    }
    return exit_ok;
  }
  if (cmd == "add") {
    if (it != users.end()) {
      return fail("user " + name + " already exists", exit_config);
    }
    User u = make_user(name);
    auto text = client_config(cfg, u, server, via);
    if (!text) {
      return fail_app(text.error(), exit_usage);
    }
    users.push_back(u);
    if (!roommate::app::write_file_like(cfg.users, render_users(users), 0600)) {
      return fail("cannot write " + cfg.users.string(), exit_runtime);
    }
    const auto link = roommate::client::import_link::make(*text);
    const auto applied = apply_change(cfg.control, "users");
    if (as_json) {
      json::print(UserAddedDoc{{name, true}, *text, link, json::applied_doc(applied)});
      return applied.ok ? exit_ok : exit_runtime;
    }
    std::fputs(text->c_str(), stdout);
    std::fprintf(stderr,
                 "user %s added; %s. Save the client config above as client.toml (chmod 600), or import it "
                 "with:\n  roommate import %s\n",
                 name.c_str(), applied.text.c_str(), link.c_str());
    return applied.ok ? exit_ok : exit_runtime;
  }
  if (it == users.end()) {
    return fail("no user " + name, exit_config);
  }
  if (cmd == "config" || cmd == "link") {
    auto text = client_config(cfg, *it, server, via);
    if (!text) {
      return fail_app(text.error(), exit_usage);
    }
    const auto link = roommate::client::import_link::make(*text);
    if (as_json) {
      json::print(UserProfileDoc{name, *text, link});
      return exit_ok;
    }
    std::fputs(cmd == "config" ? text->c_str() : (link + "\n").c_str(), stdout);
    return exit_ok;
  }
  if (cmd == "relay") {
    if (!cfg.server.relay) {
      return fail("the relay is off; turn it on with: roommated config set relay.enabled true", exit_config);
    }
    if (auto problem = prepare_relay(cfg)) {
      return fail_app(*problem, exit_config);
    }
    const auto& r = *cfg.server.relay;
    UserRelayDoc doc{name,
                     cfg.domain,
                     r.listen.port,
                     it->tokens.front(),
                     roommate::core::auth::relay_password(it->secret, r.key),
                     r.sign_in_host,
                     {}};
    doc.link = roommate::client::import_link::make(browser_part(doc));
    if (as_json) {
      json::print(doc);
    } else {
      std::printf("proxy = https://%s:%u\nuser = %s\npassword = %s\nsign_in_host = %s\nlink = %s\n", doc.server.c_str(),
                  static_cast<unsigned>(doc.port), doc.user.c_str(), doc.password.c_str(), doc.sign_in_host.c_str(),
                  doc.link.c_str());
    }
    return exit_ok;
  }
  UserEdit done = UserEdit::removed;
  UserDoc after{name, it->enabled};
  if (cmd == "remove") {
    users.erase(it);
    done = UserEdit::removed;
    after.enabled = false;
  } else if (cmd == "enable" || cmd == "disable") {
    it->enabled = cmd == "enable";
    after.enabled = it->enabled;
    done = it->enabled ? UserEdit::enabled : UserEdit::disabled;
  } else {
    return usage();
  }
  if (!roommate::app::write_file_like(cfg.users, render_users(users), 0600)) {
    return fail("cannot write " + cfg.users.string(), exit_runtime);
  }
  const auto applied = apply_change(cfg.control, "users");
  if (as_json) {
    json::print(UserChangedDoc{after, done, json::applied_doc(applied)});
  } else {
    std::fprintf(stderr, "user %s %s; %s\n", name.c_str(), edit_name(done), applied.text.c_str());
  }
  return applied.ok ? exit_ok : exit_runtime;
}

}
