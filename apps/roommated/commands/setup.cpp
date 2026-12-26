#include "commands/setup.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "config/edit_lock.hpp"
#include "config/toml_edit.hpp"
#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "core/reality/reality.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "templates.hpp"

namespace roommated {

namespace {

using roommate::core::Ipv4;
using roommate::core::Ipv4Prefix;

std::string random_hex() {
  std::array<std::uint8_t, 8> b{};
  roommate::core::crypto::random_bytes(b);
  return roommate::core::hex_encode(b);
}

// Creates the file if it is not there, for the owner of its folder. False, after saying why, when it cannot.
bool make_missing(const std::filesystem::path& file, const std::string& content, std::vector<std::string>& made) {
  std::error_code ec;
  if (std::filesystem::exists(file, ec)) {
    return true;
  }
  struct stat dir{};
  const auto folder = file.has_parent_path() ? file.parent_path() : std::filesystem::path(".");
  if (::stat(folder.c_str(), &dir) != 0 ||
      !roommate::app::write_file_atomic(file, content, 0640, dir.st_uid, dir.st_gid)) {
    std::fprintf(stderr, "error: cannot write %s: %s\n", file.c_str(), std::strerror(errno));
    return false;
  }
  made.push_back(file.string());
  return true;
}

void print_list(const char* title, const std::vector<std::string>& lines) {
  if (lines.empty()) {
    return;
  }
  std::printf("%s\n", title);
  for (const auto& l : lines) {
    std::printf("  - %s\n", l.c_str());
  }
}

std::string joined(const std::vector<std::string>& items) {
  std::string out;
  for (const auto& i : items) {
    out += (out.empty() ? "" : ", ") + i;
  }
  return out;
}

}

std::optional<Ipv4Prefix> free_pool(const std::vector<Ipv4Prefix>& networks) {
  for (unsigned second = 66; second < 100; ++second) {
    const Ipv4Prefix p{Ipv4{(10u << 24) | (second << 16)}, 24};
    if (std::none_of(networks.begin(), networks.end(),
                     [&](const Ipv4Prefix& n) { return p.contains(n.network()) || n.contains(p.network()); })) {
      return p;
    }
  }
  return std::nullopt;
}

std::string first_config(const std::filesystem::path& config_path, const Machine& machine) {
  TomlText doc(server_template);
  // With every range in use the template's stays, and `tunnel.pool` is the operator's to change.
  if (const auto pool = free_pool(machine.networks)) {
    doc.set("tunnel", "pool", toml_str(pool->str()));
  }
  doc.set("reality", "private_key",
          toml_str(roommate::core::base64::encode(roommate::core::reality::generate_key().priv, true)));
  doc.set("reality", "short_ids", toml_strs({random_hex()}));
  doc.set("websocket", "path", toml_str("/" + random_hex()));
  const auto at = toml_str("0.0.0.0:" + std::to_string(machine.port));
  if (!machine.site.empty()) {
    doc.set("reality", "enabled", "true");
    doc.set("reality", "listen", at);
    doc.set("reality", "target", toml_str("127.0.0.1:" + std::to_string(https_port)));
    doc.set("reality", "server_names", toml_strs({machine.site}));
    doc.set("websocket", "enabled", "false");
    doc.set("quic", "enabled", "false");
  } else {
    doc.set("websocket", "address", at);
    doc.set("quic", "listen", at);
  }
  // A configuration in another folder has its users and catalog next to it.
  const DaemonConfig defaults;
  if (const auto folder = config_path.parent_path(); folder != defaults.users.parent_path()) {
    doc.set("server", "users", toml_str((folder / defaults.users.filename()).string()));
    doc.set("routing", "catalog", toml_str((folder / defaults.catalog.filename()).string()));
  }
  return doc.text();
}

SetupReport setup_report(const Machine& m, const std::vector<std::string>& services) {
  SetupReport r;
  const auto port = std::to_string(m.port);
  const bool moved = m.port != https_port;
  if (moved) {
    r.did.push_back("Chose port " + port + " for devices, because port 443 is used by " +
                    (m.owner.empty() ? "another program" : m.owner) + ".");
  }
  if (!m.site.empty()) {
    r.did.push_back("Turned on REALITY with your website " + m.site + " in front: whoever opens port " + port +
                    " without a key gets that website.");
    r.did.push_back("Left WebSocket and QUIC off.");
  } else {
    r.did.push_back("Turned on WebSocket and QUIC on port " + port +
                    ", with a certificate Roommate makes itself. Visitors see \"Not Found\".");
    if (m.passed_over.size() == 1) {
      r.did.push_back("Did not use your website " + m.passed_over.front() +
                      " for REALITY: " + (m.why_not.empty() ? "it does not suit it" : m.why_not) + ".");
    } else if (m.passed_over.size() > 1) {
      r.did.push_back("Did not use a website for REALITY: there are several (" + joined(m.passed_over) +
                      "), and which one is yours to choose.");
    }
  }
  if (!services.empty()) {
    r.did.push_back("Sends only these services through the VPN: " + joined(services) +
                    ". All other traffic goes directly.");
  }
  r.did.push_back("Did not change your web server, your own firewall rules or any other program.");
  r.did.push_back(
      "While it runs, the service has firewall rules of its own, in the nftables table \"roommated\": they pass "
      "users' traffic on to the internet and keep users out of this server and private networks. Installing the "
      "package turned on IPv4 forwarding "
      "(net.ipv4.ip_forward), which that needs.");

  r.advice.push_back(
      "Add the first user: sudo roommated user add NAME --server ADDRESS (the address devices reach this "
      "server at), or use the Roommate app: Servers > Add Server.");
  r.advice.push_back("If this server has a firewall, open TCP port " + port +
                     (m.site.empty() ? " and UDP port " + port : "") + ".");
  if (moved) {
    r.advice.push_back("Move Roommate to port 443 if you can: some networks allow no other. " +
                       (m.site.empty()
                            ? std::string("The program there now has to move first.")
                            : "Your web server has to move to a local port first; the server guide shows how "
                              "(\"Your own website, with the VPN in front of it\")."));
  }
  if (!m.site.empty()) {
    r.advice.push_back(
        "Networks your users are on can read the name " + m.site +
        " when they connect. If it should not be linked to the VPN, choose another website: see \"Another "
        "website\" in the server guide.");
  } else {
    r.advice.push_back(
        "Choose what visitors to the server see: \"Choose how clients connect\" in the server guide, or "
        "Website in the app.");
  }
  return r;
}

int setup_command(const std::filesystem::path& config_path, const Look& look) {
  std::error_code ec;
  if (config_path.has_parent_path()) {
    std::filesystem::create_directories(config_path.parent_path(), ec);
  }
  auto lock = lock_edits(config_path);
  if (!lock) {
    std::fprintf(stderr, "error: %s\n", lock.error().c_str());
    return roommate::app::exit_runtime;
  }
  std::vector<std::string> made;
  std::optional<Machine> machine;
  if (!std::filesystem::exists(config_path, ec)) {
    machine = decide(routes(), look);
    if (!make_missing(config_path, first_config(config_path, *machine), made)) {
      return roommate::app::exit_runtime;
    }
  }
  const auto cfg = load_config(config_path);
  if (!cfg) {
    roommate::app::report(cfg.error());
    return roommate::app::exit_config;
  }
  if (!make_missing(cfg->users, users_template, made) || !make_missing(cfg->catalog, catalog_template, made)) {
    return roommate::app::exit_runtime;
  }
  if (made.empty()) {
    std::printf("Roommate's files are all there; nothing was changed.\n");
    return roommate::app::exit_ok;
  }
  SetupReport report;
  if (machine) {
    std::vector<std::string> services;
    if (const auto catalog = load_catalog(cfg->catalog)) {
      for (const auto& s : catalog->services) {
        services.push_back(s.name);
      }
    }
    report = setup_report(*machine, services);
  }
  if (auto problem = catalog_problem(*cfg); !problem.empty()) {
    report.advice.push_back(std::move(problem));
  }
  report.did.insert(report.did.begin(), "Made " + joined(made) + ".");
  print_list("What Roommate did:", report.did);
  print_list("What we advise you to do:", report.advice);
  return roommate::app::exit_ok;
}

}
