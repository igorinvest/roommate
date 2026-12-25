#pragma once

// The fixed answers in what roommated prints with --json. Each is written as its name.

#include <cstdint>

namespace roommate::admin {

// What happened when a command asked the running server to take its change.
enum class ApplyState : std::uint8_t {
  applied,
  not_running,  // taken when it starts
  by_hand,      // no control socket
  refused,      // the server answered with an error or is closed to this account
  unreachable,
};

enum class UserEdit : std::uint8_t { removed, enabled, disabled };

// The type of a setting's value.
enum class SettingKind : std::uint8_t { text, integer, boolean, texts, integers };

// The website visitors to the server see: on this server, somewhere else, or none.
enum class SiteKind : std::uint8_t { own, other, none };

enum class RefreshResult : std::uint8_t {
  updated,
  failed,     // nothing usable came back
  too_many,
  held_back,  // changed too much
};

enum class CheckResult : std::uint8_t { ok, fail, warn };

}
