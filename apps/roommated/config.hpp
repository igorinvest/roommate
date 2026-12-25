#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "admin/states.hpp"
#include "app_error.hpp"
#include "core/base/net.hpp"
#include "cover_check.hpp"
#include "server/platform.hpp"
#include "server/settings.hpp"

namespace roommated {

using roommate::admin::SettingKind;
using roommate::admin::SiteKind;
using roommate::app::AppError;

// The server configuration (server.toml). `server` is what the server library runs with; the other
// fields are used only by roommated itself.
struct DaemonConfig {
  roommate::server::ServerSettings server = [] {
    roommate::server::ServerSettings s;
    s.routing = roommate::server::RoutingMode::listed;
    return s;
  }();
  // [websocket] domain: goes into client profiles and is used by the self-test.
  std::string domain;
  // The WebSocket certificate's fingerprint for links; set by prepare_certificates().
  std::string websocket_pin;
  // The certificate Roommate makes itself, with its key.
  std::filesystem::path own_certificate = "/var/lib/roommated/certificate.pem";
  // Next to it: the server's copy of the website's certificate, for QUIC behind a web server, and the
  // certificate uploaded with `config import-certificate`. Each is one PEM file with the key.
  std::filesystem::path website_certificate() const { return own_certificate.parent_path() / "website.pem"; }
  std::filesystem::path uploaded_certificate() const { return own_certificate.parent_path() / "uploaded.pem"; }
  bool reality_shaping = true;
  std::filesystem::path users = "/etc/roommate/users.toml";
  // Local socket through which commands tell the running server to apply what they changed;
  // empty: none.
  std::filesystem::path control = "/run/roommated/control.sock";
  // Each user's traffic, kept across restarts; empty: not kept.
  std::filesystem::path usage = "/var/lib/roommated/usage.toml";
  std::filesystem::path catalog = "/etc/roommate/catalog.toml";
  std::filesystem::path ranges = "/var/lib/roommated/ranges.toml";
  std::string ripe_url = "https://stat.ripe.net/data/announced-prefixes/data.json?resource=AS{asn}";
  std::filesystem::path sources_ca;
  std::string log_level = "info";
  std::string log_format = "text";
  unsigned stats_interval_s = 300;
  // Settings the loader did not recognise, as "section.key".
  std::vector<std::string> unknown;

  bool operator==(const DaemonConfig&) const = default;
  bool listed() const { return server.routing == roommate::server::RoutingMode::listed; }
};

// One setting of server.toml, for `roommated config` and the documentation.
struct KeyInfo {
  std::string_view section;
  std::string_view name;
  SettingKind kind;
  std::string_view fallback;
  std::string_view help;
};

std::span<const KeyInfo> config_keys();
const KeyInfo* find_key(std::string_view dotted);

std::expected<DaemonConfig, AppError> load_config(const std::filesystem::path& path);
std::expected<DaemonConfig, AppError> parse_config(std::string_view text, const std::filesystem::path& path);
// Only [routing] and [server]: what `catalog refresh` needs, without checking the rest.
std::expected<DaemonConfig, AppError> load_sources_config(const std::filesystem::path& path);

struct User {
  std::string id;
  std::vector<std::uint8_t> secret;
  std::vector<std::string> tokens;
  bool enabled = true;
};

std::expected<std::vector<User>, AppError> load_users(const std::filesystem::path& path);
std::expected<std::vector<User>, AppError> parse_users(std::string_view text, const std::filesystem::path& path);

struct CatalogFile {
  std::string version;
  // A service as the server library knows it, and where its ranges are downloaded from.
  struct Service : roommate::server::CatalogService {
    std::vector<std::uint32_t> asns;
    std::vector<std::string> ranges_urls;
  };
  std::vector<Service> services;
};

std::expected<CatalogFile, AppError> load_catalog(const std::filesystem::path& path);
// Why clients would get no services in listed mode, and what to do about it; empty: they get some.
std::string catalog_problem(const DaemonConfig& cfg);
std::expected<CatalogFile, AppError> parse_catalog(std::string_view text, const std::filesystem::path& path);

// What visitors to the server see with this configuration, and that site's name.
struct Website {
  SiteKind kind = SiteKind::none;
  std::string name;
};
Website website(const DaemonConfig& cfg);

// The TCP port devices connect to: REALITY's, else WebSocket's own, else 443 at the web server in front.
std::uint16_t device_port(const DaemonConfig& cfg);
// What works but could be better, for the operator; empty when there is nothing.
std::string advice(const DaemonConfig& cfg);

// Whether QUIC runs with the copy of the website's certificate.
bool uses_website_certificate(const DaemonConfig& cfg);

// Looks at the website REALITY is to show (check_cover); tests give their own.
using CoverCheck = std::function<CoverVerdict(const std::string& host, std::uint16_t port, const std::string& name)>;
int config_command(const std::filesystem::path& config_path, int argc, char** argv,
                   const CoverCheck& check = check_cover);

}
