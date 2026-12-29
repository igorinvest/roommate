#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "client/profile/profile.hpp"
#include "client/settings.hpp"
#include "core/base/errc.hpp"
#include "core/tunnel/shaping.hpp"
#include "log/log.hpp"

// What every app does with a profile before and while it runs the client: the user's choices on top of it, and
// words for what went wrong.

namespace roommate::app {

// What the user changed. Empty values keep the profile's choice.
struct TunnelChoices {
  std::optional<client::Routing> routing;
  std::optional<client::DataPath> path;
  // Used while the server has it.
  std::optional<client::Way> way;
  // The ways in the server told about last time (client::learned_ways); empty before the first connection.
  std::string ways;
  // Off: stay on WebSocket even when the server offers QUIC.
  bool quic = true;
  // Replaces the profile's list.
  std::optional<std::vector<std::string>> services;
};

void apply_choices(client::Profile& profile, const TunnelChoices& choices);

// The client's settings for a profile that somebody else wrote: it names no file on this device.
client::ClientSettings tunnel_settings(const client::Profile& profile);
// What the profile's way in needs, or null.
std::shared_ptr<core::TrafficShaping> tunnel_shaping(const client::Profile& profile,
                                                     const client::ClientSettings& settings);

// The profile in a roommate://import/ link, or why there is none.
std::expected<std::string, std::string> profile_from_link(std::string_view link);

std::string profile_error_text(const client::ProfileError& e);
// Why the client ended by itself.
const char* tunnel_end_text(core::Errc e);
// "reality", "ws" or "quic": what carries the tunnel now.
const char* transport_name(const client::StatusInfo& status, bool reality);
// A line for the log that the user sees.
std::string tunnel_log_line(log::Event e, std::span<const log::LogField> fields);

}
