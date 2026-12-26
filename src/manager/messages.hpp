#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "manager/keys.hpp"
#include "manager/roommated.hpp"

// What the manager keeps about servers, what the app asks it and what it answers.
namespace roommate::manager {

enum class KeySource : std::uint8_t {
  device,  // this device's key (Secure Enclave or Keychain)
  file,    // an imported key file, kept as a secret
};

// The name an imported key file is kept under.
inline std::string key_file_secret(const std::string& key_id) { return "keyfile:" + key_id; }

// How the login runs roommated.
enum class Access : std::uint8_t {
  root,
  sudo,
  needs_sudo,  // not root, and sudo -n does not work yet
};

enum class ServerState : std::uint8_t {
  checking,
  running,
  stopped,
  not_set_up,
  broken,
  not_installed,
  needs_sudo,
  unreachable
};

enum class ErrorKind : std::uint8_t {
  // As Fail says.
  server,
  not_installed,
  needs_sudo,
  limited_key,
  unreadable,
  connection,
  request,  // the app asked for something that makes no sense
  key,      // not a private key file
  refused,  // the server did not accept the key
  bad_key,
};

struct KeyRef {
  KeySource kind = KeySource::device;
  std::string id;
  std::string label;
};

struct ServerRecord {
  std::string id;
  std::string name;
  std::string label;
  std::string host;
  std::uint16_t port = 22;
  std::string user = "root";
  KeyRef key;
  // The host key fingerprint accepted when the server was added.
  std::string host_key;
  Access access = Access::root;
  // The address users' devices connect to, when it is not `host`.
  std::string client_address;
};

struct Book {
  std::vector<ServerRecord> servers;
};

struct KeySpec {
  KeySource kind = KeySource::device;
  std::string text;
  std::string passphrase;
  std::string label;
};

struct AppRequest {
  std::uint64_t id = 0;
  std::string what;
  std::string server;
  std::vector<std::string> servers;
  std::optional<std::string> name;
  std::optional<std::string> label;
  std::optional<std::string> address;
  std::string host;
  std::uint16_t port = 22;
  std::string user;
  std::optional<KeySpec> key;
  std::string pending;
  std::string setting;
  std::string value;
  // catalog.add: the community list the service follows; empty: none.
  std::string list;
  // catalog.remove: the service's id.
  std::string service;
  // settings.set with several settings: all of them are saved, or none.
  std::map<std::string, std::string> changes;
  std::string fingerprint;
  int to = 0;
  bool limited = false;
};

struct ErrorOut {
  ErrorKind kind = ErrorKind::unreadable;
  std::string key;
  std::string message;
};

struct ServerView {
  std::string id;
  std::string name;
  std::string label;
  std::string host;
  std::uint16_t port = 22;
  std::string user;
  std::string key;
  std::string fingerprint;
  Access access = Access::root;
  std::string client_address;
  ServerState state = ServerState::checking;
  std::string message;
  std::optional<admin::StatusDoc> status;
  unsigned connected_now = 0;
  unsigned users = 0;
  admin::Bytes month;
  // For needs_sudo: the line to add to /etc/sudoers.d/roommated.
  std::string sudoers_line;
  // The address that goes into users' links.
  std::string link_address;
  // Screens that work in this state.
  bool ready = false;
};

struct ServersEvent {
  std::string event = "servers";
  std::vector<ServerView> servers;
};

struct SettingRow {
  std::string key;
  admin::SettingKind kind = admin::SettingKind::text;
  std::string help;
  std::string fallback;
  bool set = false;
  // The value as an operator types it (lists comma-separated); empty when not set.
  std::string text;
  std::string error;
  // How to show it.
  std::string label;
  std::string pane;
  std::string explain;
  std::vector<std::string> choices;
  std::string unit;
  bool links = false;
};

struct SettingRows {
  std::vector<SettingRow> settings;
  std::optional<admin::CertificateDoc> certificate;
  std::optional<admin::WebsiteDoc> website;
};

struct SettingChanged {
  bool set = false;
  // The new value, as in SettingRow.
  std::string text;
  bool restart_needed = false;
  // A restart can be done from here (`roommated restart`); `restart_command` is for the server's terminal.
  bool can_restart = false;
  std::string restart_command;
  // The change goes into client configurations: these users need a new import link.
  bool new_links = false;
  std::vector<std::string> users;
};

struct AccessKey {
  std::string fingerprint;
  std::string device;
  bool limited = false;
  bool this_device = false;
};

struct AccessView {
  // The login's key runs only roommated, so the keys cannot be read from here.
  bool limited = false;
  std::vector<AccessKey> keys;
  std::size_t others = 0;
};

struct UserChange {
  admin::UserEdit change = admin::UserEdit::enabled;
  admin::AppliedDoc applied;
  // Set when the change was saved but the running server did not take it.
  std::string warning;
};

struct ServiceAdded {
  admin::ServiceDoc service;
  std::string warning;  // as in UserChange
};

struct ServiceRemoved {
  std::string id;
  std::string warning;  // as in UserChange
};

struct AddResult {
  std::string server;
  std::string server_name;
  bool ok = false;
  std::string link;
  std::string error;
  std::string warning;
};

struct AddResults {
  std::vector<AddResult> results;
};

struct Pending {
  std::string pending;
  std::string fingerprint;
};

struct Connected {
  std::string user;
  std::string link;
  bool added = false;
};

struct KeyLineOut {
  std::string line;
  std::string fingerprint;
};

struct NameCheck {
  bool ok = false;
  std::string rule;
  std::string suggestion;
};

struct NameOut {
  std::string name;
};

struct Done {
  bool ok = true;
};

}

template <>
struct glz::meta<roommate::manager::KeySource> {
  using enum roommate::manager::KeySource;
  static constexpr auto value = enumerate(device, file);
};

template <>
struct glz::meta<roommate::manager::Access> {
  using enum roommate::manager::Access;
  static constexpr auto value = enumerate(root, sudo, needs_sudo);
};

template <>
struct glz::meta<roommate::manager::ServerState> {
  using enum roommate::manager::ServerState;
  static constexpr auto value =
      enumerate(checking, running, stopped, not_set_up, broken, not_installed, needs_sudo, unreachable);
};

template <>
struct glz::meta<roommate::manager::ErrorKind> {
  using enum roommate::manager::ErrorKind;
  static constexpr auto value =
      enumerate(server, not_installed, needs_sudo, limited_key, unreadable, connection, request, key, refused, bad_key);
};

template <>
struct glz::meta<roommate::manager::AppRequest> {
  using T = roommate::manager::AppRequest;
  static constexpr auto value =
      object("id", &T::id, "do", &T::what, "server", &T::server, "servers", &T::servers, "name", &T::name, "label",
             &T::label, "address", &T::address, "host", &T::host, "port", &T::port, "user", &T::user, "key", &T::key,
             "pending", &T::pending, "setting", &T::setting, "value", &T::value, "list", &T::list, "service",
             &T::service, "changes", &T::changes, "fingerprint", &T::fingerprint, "to", &T::to, "limited", &T::limited);
};

template <>
struct glz::meta<roommate::manager::SettingRow> {
  using T = roommate::manager::SettingRow;
  static constexpr auto value =
      object("key", &T::key, "kind", &T::kind, "help", &T::help, "default", &T::fallback, "set", &T::set, "text",
             &T::text, "error", &T::error, "label", &T::label, "pane", &T::pane, "explain", &T::explain, "choices",
             &T::choices, "unit", &T::unit, "links", &T::links);
};
