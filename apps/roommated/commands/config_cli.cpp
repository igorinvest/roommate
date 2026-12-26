#define TOML_EXCEPTIONS 0
#include "commands/config_cli.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <iostream>
#include <iterator>
#include <optional>

#include <toml++/toml.hpp>

#include "commands/json_out.hpp"
#include "commands/remote.hpp"
#include "commands/users_cli.hpp"
#include "config/config.hpp"
#include "config/config_text.hpp"
#include "config/edit_lock.hpp"
#include "config/toml_edit.hpp"
#include "core/base/text.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "machine/certificate.hpp"
#include "machine/ports.hpp"
#include "machine/relay.hpp"
#include "machine/web_server.hpp"

// `roommated config`: shows and changes the settings in server.toml.
namespace roommated {

namespace {

// Settings that go into client profiles (users_cli.cpp builds them) so that changing one breaks the
// links users have: every user needs a new import link.
bool in_client_profiles(std::string_view dotted) {
  static constexpr std::array<std::string_view, 11> keys{
      "reality.listen",    "reality.server_names", "reality.private_key", "reality.short_ids",
      "reality.shaping",   "websocket.domain",     "websocket.path",      "websocket.certificate",
      "websocket.address", "websocket.cert",       "websocket.listen"};
  return std::find(keys.begin(), keys.end(), dotted) != keys.end();
}

int config_usage() {
  std::fprintf(
      stderr,
      "usage: roommated [-c CONFIG] config keys\n"
      "       roommated [-c CONFIG] config list\n"
      "       roommated [-c CONFIG] config get SECTION.KEY\n"
      "       roommated [-c CONFIG] config set SECTION.KEY VALUE [SECTION.KEY VALUE...]   (all of them, or none)\n"
      "       roommated [-c CONFIG] config unset SECTION.KEY\n"
      "       roommated [-c CONFIG] config import-certificate < FILE   (certificate and key, PEM)\n"
      "Each takes --json: one JSON object on stdout, for programs.\n");
  return roommate::app::exit_usage;
}

const char* kind_name(SettingKind k) {
  switch (k) {
    case SettingKind::text:
      return "text";
    case SettingKind::integer:
      return "number";
    case SettingKind::boolean:
      return "true/false";
    case SettingKind::texts:
      return "list of texts";
    case SettingKind::integers:
      return "list of numbers";
  }
  return "";
}

// The TOML form of a value typed on the command line; lists are comma-separated.
std::optional<std::string> toml_value(const KeyInfo& k, const std::string& v) {
  auto items = [&v] {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= v.size()) {
      auto comma = v.find(',', pos);
      auto item = std::string(
          roommate::core::trim(v.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos)));
      if (!item.empty()) {
        out.push_back(item);
      }
      if (comma == std::string::npos) {
        break;
      }
      pos = comma + 1;
    }
    return out;
  };
  auto is_integer = [](const std::string& s) {
    return !s.empty() &&
           std::all_of(s.begin() + (s[0] == '-' ? 1 : 0), s.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
           s != "-";
  };
  switch (k.kind) {
    case SettingKind::text:
      return toml_str(v);
    case SettingKind::integer:
      return is_integer(v) ? std::optional<std::string>(v) : std::nullopt;
    case SettingKind::boolean:
      return v == "true" || v == "false" ? std::optional<std::string>(v) : std::nullopt;
    case SettingKind::texts:
      return toml_strs(items());
    case SettingKind::integers: {
      std::string out = "[";
      for (const auto& i : items()) {
        if (!is_integer(i)) {
          return std::nullopt;
        }
        out += (out.size() > 1 ? ", " : "") + i;
      }
      return out + "]";
    }
  }
  return std::nullopt;
}

}

namespace config_docs {

using roommate::admin::ConfigValue;
using roommate::admin::KeyDoc;
using roommate::admin::KeysDoc;
using roommate::admin::ListedSettingDoc;
using roommate::admin::SettingDoc;
using roommate::admin::SettingListDoc;
using roommate::admin::SiteKind;

roommate::admin::WebsiteDoc website_doc(const DaemonConfig& cfg) {
  const auto site = website(cfg);
  const auto& s = cfg.server;
  roommate::admin::WebsiteDoc out{site.kind,
                                  site.name,
                                  s.reality.has_value(),
                                  s.websocket.has_value(),
                                  s.quic.has_value(),
                                  {},
                                  0,
                                  device_ports(cfg).main(),
                                  advice(cfg),
                                  {},
                                  {},
                                  0,
                                  second_port(cfg).value_or(0)};
  if (site.kind == SiteKind::own && s.reality) {
    out.port = s.reality->target_port;
  }
  if (s.websocket && s.websocket->tls) {
    out.websocket_port = *device_ports(cfg).websocket;
  }
  if (s.websocket && !s.websocket->tls) {
    const auto& ws = *s.websocket;
    const auto at = ws.unix_path.empty() ? ws.listen.str() : "unix:" + ws.unix_path;
    out.nginx = nginx_lines(ws.path, at);
    out.caddy = caddy_lines(cfg.domain, ws.path, at);
  }
  if (s.websocket && !s.websocket->tls && cfg.domain.empty()) {
    out.problem = "WebSocket is on, but devices cannot use it yet: it has no domain.";
  } else if (site.kind == SiteKind::other && s.websocket && !s.websocket->tls) {
    out.problem = "WebSocket is on, but visitors on port 443 go to another website, so devices cannot use it.";
  }
  return out;
}

// The typed value of a setting as written in the file, for --json.
std::optional<ConfigValue> typed_value(const KeyInfo& k, const std::string& raw) {
  auto parsed = toml::parse("v = " + raw);
  if (!parsed) {
    return std::nullopt;
  }
  const auto* node = parsed.table().get("v");
  if (node == nullptr) {
    return std::nullopt;
  }
  switch (k.kind) {
    case SettingKind::text:
      if (auto v = node->value<std::string>()) {
        return ConfigValue(*v);
      }
      break;
    case SettingKind::integer:
      if (auto v = node->value<std::int64_t>()) {
        return ConfigValue(*v);
      }
      break;
    case SettingKind::boolean:
      if (auto v = node->value<bool>()) {
        return ConfigValue(*v);
      }
      break;
    case SettingKind::texts:
    case SettingKind::integers: {
      const auto* arr = node->as_array();
      if (arr == nullptr) {
        break;
      }
      std::vector<std::string> texts;
      std::vector<std::int64_t> numbers;
      for (const auto& item : *arr) {
        if (auto t = item.value<std::string>(); t && k.kind == SettingKind::texts) {
          texts.push_back(*t);
        } else if (auto n = item.value<std::int64_t>(); n && k.kind == SettingKind::integers) {
          numbers.push_back(*n);
        } else {
          return std::nullopt;
        }
      }
      return k.kind == SettingKind::texts ? ConfigValue(texts) : ConfigValue(numbers);
    }
  }
  return std::nullopt;
}

std::vector<std::string> enabled_users(const DaemonConfig& cfg) {
  std::vector<std::string> out;
  if (const auto users = load_users(cfg.users)) {
    for (const auto& u : *users) {
      if (u.enabled) {
        out.push_back(u.id);
      }
    }
  }
  return out;
}

// What is wrong with a valid configuration on this machine, checked before it is saved: the website
// REALITY shows, and the certificate WebSocket and QUIC use.
std::optional<AppError> check_change(const DaemonConfig* before, const DaemonConfig& after, const CoverCheck& check) {
  const auto& r = after.server.reality;
  const auto* was = before != nullptr && before->server.reality ? &*before->server.reality : nullptr;
  if (r && (was == nullptr || was->target_host != r->target_host || was->target_port != r->target_port ||
            was->server_names != r->server_names)) {
    const auto& name = r->server_names.front();
    const auto at = r->target_host + ":" + std::to_string(r->target_port);
    const auto v = check(r->target_host, r->target_port, name);
    if (!v.reached) {
      return AppError{"", "reality.target", "no HTTPS website answers at " + at};
    }
    if (v.profile.version != 0x0304) {
      return AppError{"", "reality.target", at + " does not use TLS 1.3, which REALITY needs"};
    }
    if (!v.profile.verified) {
      return AppError{"", "reality.server_names", "the website at " + at + " has no valid certificate for " + name};
    }
  }
  const auto& w = after.server.websocket;
  std::error_code ec;
  if (w && w->tls && w->tls->cert_file == after.uploaded_certificate() &&
      !std::filesystem::exists(after.uploaded_certificate(), ec)) {
    return AppError{"", "websocket.certificate",
                    "no certificate was sent yet; upload yours first (roommated config import-certificate)"};
  }
  const bool same = before != nullptr && uses_website_certificate(*before) && before->domain == after.domain;
  if (uses_website_certificate(after) && !same) {
    if (auto problem = copy_website_certificate(after)) {
      return problem;
    }
  }
  const bool relay_as_before = before != nullptr && before->server.relay == after.server.relay &&
                               before->domain == after.domain && before->server.dns == after.server.dns;
  return after.server.relay && !relay_as_before ? relay_problem(after) : std::nullopt;
}

// The relay uses the server's HTTPS port. When it is turned on and there is none yet, this writes one down.
void give_relay_a_port(TomlText& doc, const std::filesystem::path& path) {
  auto without = doc;
  without.remove("relay", "enabled");
  const auto cfg = parse_config(without.text(), path);
  if (!cfg || (cfg->server.websocket && cfg->server.websocket->tls)) {
    return;
  }
  const auto now = parse_config(doc.text(), path);
  if (doc.raw("websocket", "address") && now) {
    return;
  }
  if (const auto port = relay_port(*cfg)) {
    doc.set("websocket", "address", toml_str("0.0.0.0:" + std::to_string(*port)));
  }
}

int report_change(const SettingDoc& out, bool as_json) {
  if (as_json) {
    json::print(out);
    return roommate::app::exit_ok;
  }
  std::fprintf(stderr, "done\n");
  if (out.new_links.value_or(false)) {
    std::string names;
    for (const auto& n : *out.users) {
      names += (names.empty() ? "" : ", ") + n;
    }
    std::fprintf(stderr,
                 "Clients need a new configuration for this change%s%s.\n"
                 "Print each user's new import link with: roommated user link NAME --server ADDRESS\n",
                 names.empty() ? "" : ": users ", names.c_str());
  }
  if (out.restart.value_or(false)) {
    std::fprintf(stderr, "Apply it with: roommated restart\n");
  }
  return roommate::app::exit_ok;
}

// Keeps the certificate and key from standard input on the server. websocket.certificate = "files"
// uses it; when that is so already, the new one replaces the old at the next restart.
int import_certificate(const std::filesystem::path& config_path, bool as_json) {
  const std::string dotted = "websocket.certificate";
  const auto fail = [&](const AppError& e, int code) {
    if (as_json) {
      return json::fail(e, code);
    }
    roommate::app::report(e);
    return code;
  };
  const std::string pem{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
  if (auto what = check_uploaded(pem); !what.empty()) {
    return fail(AppError{"", dotted, what}, roommate::app::exit_usage);
  }
  const auto cfg = load_config(config_path);
  if (!cfg) {
    return fail(cfg.error(), roommate::app::exit_config);
  }
  if (auto problem = store_certificate(cfg->uploaded_certificate(), pem)) {
    return fail(*problem, roommate::app::exit_runtime);
  }
  const auto& w = cfg->server.websocket;
  const bool used = w && w->tls && w->tls->cert_file == cfg->uploaded_certificate();
  SettingDoc out{dotted, false,        std::nullopt, std::string(find_key(dotted)->fallback),
                 used,   std::nullopt, std::nullopt};
  if (used && !cfg->server.reality) {
    out.new_links = true;
    out.users = enabled_users(*cfg);
  }
  return report_change(out, as_json);
}

}

int config_command(const std::filesystem::path& config_path, int argc, char** argv, const CoverCheck& check) {
  using roommate::app::exit_config;
  using roommate::app::exit_ok;
  using roommate::app::exit_runtime;
  using roommate::app::exit_usage;
  using namespace config_docs;
  const bool as_json = json::take_flag(argc, argv);
  auto fail = [&](std::string key, std::string message, int code) {
    if (as_json) {
      return json::fail(std::move(key), std::move(message), code);
    }
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return code;
  };
  if (argc < 1) {
    return config_usage();
  }
  const std::string cmd = argv[0];
  if (cmd == "keys" && argc == 1) {
    if (as_json) {
      KeysDoc doc;
      for (const auto& k : config_keys()) {
        doc.keys.push_back(
            {std::string(k.section) + "." + std::string(k.name), k.kind, std::string(k.help), std::string(k.fallback)});
      }
      json::print(doc);
      return exit_ok;
    }
    for (const auto& k : config_keys()) {
      std::printf("%s.%s\t%s\t%s%s%s\n", std::string(k.section).c_str(), std::string(k.name).c_str(), kind_name(k.kind),
                  std::string(k.help).c_str(), k.fallback.empty() ? "" : " Default: ", std::string(k.fallback).c_str());
    }
    return exit_ok;
  }
  if (cmd == "list" && argc == 1) {
    const auto text = roommate::app::read_file(config_path);
    if (!text) {
      return fail("", "cannot read " + config_path.string(), exit_config);
    }
    TomlText doc(*text);
    SettingListDoc list;
    // In the order people see them.
    for (const auto& t : setting_texts()) {
      const std::string dotted(t.key);
      const auto& k = *find_key(dotted);
      const auto raw = doc.raw(k.section, k.name);
      if (!as_json) {
        std::printf("%s\t%s\n", dotted.c_str(),
                    raw ? raw->c_str() : (std::string(k.fallback) + "\t(not set; default)").c_str());
        continue;
      }
      ListedSettingDoc s;
      s.key = dotted;
      s.kind = k.kind;
      s.help = std::string(k.help);
      s.fallback = std::string(k.fallback);
      s.set = raw.has_value();
      if (raw) {
        s.value = typed_value(k, *raw);
      }
      s.label = std::string(t.label);
      s.pane = std::string(t.pane);
      s.explain = std::string(t.explain);
      for (std::size_t at = 0; !t.choices.empty() && at <= t.choices.size();) {
        const auto comma = std::min(t.choices.find(',', at), t.choices.size());
        s.choices.emplace_back(t.choices.substr(at, comma - at));
        at = comma + 1;
      }
      s.unit = std::string(t.unit);
      s.links = in_client_profiles(dotted);
      list.settings.push_back(std::move(s));
    }
    if (as_json) {
      const auto cfg = parse_config(*text, config_path);
      if (cfg && cfg->server.websocket) {
        list.certificate = describe_certificate(*cfg);
      }
      if (cfg) {
        list.website = website_doc(*cfg);
      }
      json::print(list);
    }
    return exit_ok;
  }
  if (cmd == "import-certificate" && argc == 1) {
    return import_certificate(config_path, as_json);
  }
  const bool pairs = cmd == "set" && argc >= 3 && argc % 2 == 1;
  if (!pairs && !((cmd == "get" || cmd == "unset") && argc == 2)) {
    return config_usage();
  }
  struct Change {
    std::string dotted;
    const KeyInfo* key;
    std::string value;
  };
  std::vector<Change> changes;
  for (int i = 1; i < argc; i += 2) {
    const auto* key = find_key(argv[i]);
    if (key == nullptr) {
      return fail(argv[i], std::string("no setting ") + argv[i] + "; see: roommated config keys", exit_usage);
    }
    if (cmd != "get" && limited_key() && path_setting(argv[i])) {
      return fail(argv[i], "this key may not change settings that name files", exit_usage);
    }
    changes.push_back({argv[i], key, pairs ? argv[i + 1] : ""});
  }
  const auto& [dotted, key, first_value] = changes.front();
  std::optional<EditLock> lock;
  if (cmd != "get") {
    auto locked = lock_edits(config_path);
    if (!locked) {
      return fail("", locked.error(), exit_runtime);
    }
    lock = std::move(*locked);
  }
  const auto text = roommate::app::read_file(config_path);
  if (!text) {
    return fail("", "cannot read " + config_path.string(), exit_config);
  }
  TomlText doc(*text);
  // Of several settings, the reply names the first.
  SettingDoc out{dotted, false, std::nullopt, std::string(key->fallback), std::nullopt, std::nullopt, std::nullopt};
  if (cmd == "get") {
    const auto raw = doc.raw(key->section, key->name);
    if (as_json) {
      out.set = raw.has_value();
      if (raw) {
        out.value = typed_value(*key, *raw);
      }
      json::print(out);
    } else if (raw) {
      std::printf("%s\n", raw->c_str());
    } else {
      std::printf("%s\t(not set; default)\n", std::string(key->fallback).c_str());
    }
    return exit_ok;
  }
  for (const auto& c : changes) {
    if (cmd == "unset") {
      doc.remove(c.key->section, c.key->name);
      continue;
    }
    const auto value = toml_value(*c.key, c.value);
    if (!value) {
      return fail(c.dotted, c.dotted + " expects a " + kind_name(c.key->kind), exit_usage);
    }
    doc.set(c.key->section, c.key->name, *value);
  }
  if (cmd == "set") {
    out.set = true;
    out.value = typed_value(*key, *doc.raw(key->section, key->name));
  }
  if (std::any_of(changes.begin(), changes.end(),
                  [](const Change& c) { return c.dotted == "relay.enabled" && c.value == "true"; })) {
    give_relay_a_port(doc, config_path);
  }
  const auto updated = doc.text();
  const auto before = parse_config(*text, config_path);
  auto checked = parse_config(updated, config_path);
  std::optional<AppError> problem;
  if (!checked) {
    problem = checked.error();
  } else {
    problem = check_change(before ? &*before : nullptr, *checked, check);
  }
  if (problem) {
    if (as_json) {
      return json::fail(*problem, exit_config);
    }
    roommate::app::report(*problem);
    std::fprintf(stderr, "nothing changed\n");
    return exit_config;
  }
  if (!roommate::app::write_file_like(config_path, updated, 0640)) {
    return fail("", "cannot write " + config_path.string(), exit_runtime);
  }
  out.restart = true;
  if (before && links_break(*before, *checked)) {
    out.new_links = true;
    out.users = enabled_users(*checked);
  }
  return report_change(out, as_json);
}

}
