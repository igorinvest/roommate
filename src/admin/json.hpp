#pragma once

// What roommated prints with --json (docs/server.md, "Output for programs"), in one place: roommated
// writes these and the server manager (src/manager) reads them.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <glaze/glaze.hpp>

#include "admin/states.hpp"

namespace roommate::admin {

struct ErrorBody {
  // The setting or answer the error is about, such as front.domain; empty when it is about none.
  std::string key;
  std::string message;
  std::string file;
};

struct ErrorDoc {
  ErrorBody error;
};

// What happened when a command asked the running server to take its change.
struct AppliedDoc {
  ApplyState state = ApplyState::unreachable;
  std::int64_t closed = 0;
  std::string text;

  // The server took the change, or will when it starts.
  bool ok() const {
    return state == ApplyState::applied || state == ApplyState::not_running || state == ApplyState::by_hand;
  }
};

struct Bytes {
  std::uint64_t up = 0;
  std::uint64_t down = 0;
};

// user list / add / link / remove / enable / disable
struct UserDoc {
  std::string name;
  bool enabled = true;
};

struct UserListDoc {
  std::vector<UserDoc> users;
};

struct UserAddedDoc {
  UserDoc user;
  std::string profile;
  std::string link;
  AppliedDoc applied;
};

struct UserProfileDoc {
  std::string name;
  std::string profile;
  std::string link;
};

// What a browser needs to use the relay as this user.
struct UserRelayDoc {
  std::string name;
  std::string server;
  std::uint16_t port = 0;
  std::string user;
  std::string password;
  std::string sign_in_host;
  std::string link;  // the same, to paste into the browser extension
};

struct UserChangedDoc {
  UserDoc user;
  UserEdit change = UserEdit::enabled;
  AppliedDoc applied;
};

// config keys / get / set / unset
using ConfigValue = std::variant<std::string, std::int64_t, bool, std::vector<std::string>, std::vector<std::int64_t>>;

struct KeyDoc {
  std::string key;
  SettingKind kind = SettingKind::text;
  std::string help;
  std::string fallback;
};

struct KeysDoc {
  std::vector<KeyDoc> keys;
};

struct SettingDoc {
  std::string key;
  bool set = false;
  std::optional<ConfigValue> value;
  std::string fallback;
  // Whether the running server takes the change only after a restart.
  std::optional<bool> restart;
  // The change goes into client configurations: these users need a new import link.
  std::optional<bool> new_links;
  std::optional<std::vector<std::string>> users;
};

// config list: every setting with its value, in one reply.
struct ListedSettingDoc {
  std::string key;
  SettingKind kind = SettingKind::text;
  std::string help;
  std::string fallback;
  bool set = false;
  std::optional<ConfigValue> value;
  // How to show it (see apps/roommated/config/config_text.cpp).
  std::string label;
  std::string pane;
  std::string explain;
  std::vector<std::string> choices;
  std::string unit;
  // Changing it means new import links for the users.
  bool links = false;
};

// The certificate WebSocket and QUIC use now, or why there is none.
struct CertificateDoc {
  std::string source{};  // nginx, Caddy, Let's Encrypt, Roommate or file
  std::string file{};
  std::vector<std::string> names{};
  std::int64_t until = 0;  // when it expires, Unix time
  bool trusted = false;    // a public authority vouches for it; otherwise links carry its fingerprint
  std::string problem{};   // set when there is no usable certificate; the rest is then empty
};

// What visitors to the server see, and the ways in that go with it.
struct WebsiteDoc {
  SiteKind kind = SiteKind::none;
  std::string name;
  bool reality = false;
  bool websocket = false;
  bool quic = false;
  std::string problem;  // what does not work or fit, or empty
  // For "own": the local port of the site when REALITY is in front of it, else 0.
  std::uint16_t port = 0;
  // The TCP port devices connect to, and what could be better.
  std::uint16_t listen = 443;
  std::string advice;
  // What to add to the web server's site for the hidden path, when one is in front of WebSocket.
  std::string nginx;
  std::string caddy;
  // WebSocket's own port, when it takes clients itself; else 0.
  std::uint16_t websocket_port = 0;
  // A free port for one more way in, such as WebSocket beside REALITY; 0 when none of the usual ones is.
  std::uint16_t free_port = 0;
};

struct SettingListDoc {
  std::vector<ListedSettingDoc> settings;
  std::optional<CertificateDoc> certificate;  // when WebSocket is on
  std::optional<WebsiteDoc> website;          // when the configuration is valid
};

// catalog list / add / remove / refresh
struct ServiceDoc {
  std::string id;
  std::string name;
  // Offered to clients that chose nothing (the catalog's `default`).
  bool fallback = true;
  std::vector<std::string> domains;
  // Prefixes written in the catalog, and ranges downloaded by `catalog refresh`.
  std::size_t prefixes = 0;
  bool downloads = false;
  std::size_t ranges = 0;
  std::int64_t updated = 0;
  // The network numbers and prefixes in the catalog, as `catalog add` takes them.
  std::vector<std::string> addresses;
  // The community list the domains come from, or empty.
  std::string list;
};

struct CatalogDoc {
  std::string version;
  std::vector<ServiceDoc> services;
};

struct ServiceAddedDoc {
  ServiceDoc service;
  AppliedDoc applied;
};

struct ServiceRemovedDoc {
  std::string id;
  AppliedDoc applied;
};

struct RefreshedDoc {
  std::string id;
  RefreshResult result = RefreshResult::failed;
  // Ranges the service has now: the new ones, the previous ones kept, or none.
  std::size_t ranges = 0;
};

struct RefreshDoc {
  std::vector<RefreshedDoc> services;
  AppliedDoc applied;
};

// selftest
struct CheckDoc {
  CheckResult result = CheckResult::fail;
  std::string text;
};

struct SelftestDoc {
  bool passed = false;
  std::vector<CheckDoc> checks;
};

// status
struct RealityDoc {
  std::uint16_t port = 0;
  std::string cover;
  std::string server_name;
};

struct WebSocketDoc {
  // "unix:PATH" behind a web server, or ADDRESS:PORT.
  std::string listen;
  std::string path;
  std::string domain;
  bool tls = false;
};

struct QuicDoc {
  std::uint16_t port = 0;
};

struct UserStatusDoc {
  std::string name;
  bool enabled = true;
  unsigned connected = 0;
  Bytes month;
  Bytes total;
};

struct StatusDoc {
  bool configured = false;
  std::optional<ErrorBody> error;
  // What systemd says: active, inactive, failed, activating, ...; unknown without systemd.
  std::string service;
  // The server answered on its control socket.
  bool running = false;
  std::optional<RealityDoc> reality;
  std::optional<WebSocketDoc> websocket;
  std::optional<QuicDoc> quic;
  std::string routing;
  std::int64_t started = 0;
  std::int64_t uptime_s = 0;
  std::uint64_t sessions = 0;
  std::uint64_t streams_open = 0;
  std::string month;
  std::vector<UserStatusDoc> users;
  std::vector<std::string> warnings;
  std::string advice;  // not a problem, but could be better
};

}

template <>
struct glz::meta<roommate::admin::ApplyState> {
  using enum roommate::admin::ApplyState;
  static constexpr auto value = enumerate(applied, not_running, by_hand, refused, unreachable);
};

template <>
struct glz::meta<roommate::admin::UserEdit> {
  using enum roommate::admin::UserEdit;
  static constexpr auto value = enumerate(removed, enabled, disabled);
};

template <>
struct glz::meta<roommate::admin::SettingKind> {
  using enum roommate::admin::SettingKind;
  static constexpr auto value = enumerate(text, integer, boolean, texts, integers);
};

template <>
struct glz::meta<roommate::admin::SiteKind> {
  using enum roommate::admin::SiteKind;
  static constexpr auto value = enumerate(own, other, none);
};

template <>
struct glz::meta<roommate::admin::RefreshResult> {
  using enum roommate::admin::RefreshResult;
  static constexpr auto value = enumerate(updated, failed, too_many, held_back);
};

template <>
struct glz::meta<roommate::admin::CheckResult> {
  using enum roommate::admin::CheckResult;
  static constexpr auto value = enumerate(ok, fail, warn);
};

// `default` is a keyword in C++: the field is `fallback` here and "default" in the JSON.
template <>
struct glz::meta<roommate::admin::KeyDoc> {
  using T = roommate::admin::KeyDoc;
  static constexpr auto value = object("key", &T::key, "kind", &T::kind, "help", &T::help, "default", &T::fallback);
};

template <>
struct glz::meta<roommate::admin::SettingDoc> {
  using T = roommate::admin::SettingDoc;
  static constexpr auto value = object("key", &T::key, "set", &T::set, "value", &T::value, "default", &T::fallback,
                                       "restart", &T::restart, "new_links", &T::new_links, "users", &T::users);
};

template <>
struct glz::meta<roommate::admin::ListedSettingDoc> {
  using T = roommate::admin::ListedSettingDoc;
  static constexpr auto value =
      object("key", &T::key, "kind", &T::kind, "help", &T::help, "default", &T::fallback, "set", &T::set, "value",
             &T::value, "label", &T::label, "pane", &T::pane, "explain", &T::explain, "choices", &T::choices, "unit",
             &T::unit, "links", &T::links);
};

template <>
struct glz::meta<roommate::admin::ServiceDoc> {
  using T = roommate::admin::ServiceDoc;
  static constexpr auto value = object("id", &T::id, "name", &T::name, "default", &T::fallback, "domains", &T::domains,
                                       "prefixes", &T::prefixes, "downloads", &T::downloads, "ranges", &T::ranges,
                                       "updated", &T::updated, "addresses", &T::addresses, "list", &T::list);
};
