#include "tunnel_setup.hpp"

#include <algorithm>
#include <variant>

#include "client/close_reason.hpp"
#include "client/profile/import_link.hpp"
#include "messages.hpp"

namespace roommate::app {

std::string profile_error_text(const client::ProfileError& e) {
  std::string what;
  switch (e.problem) {
    case client::ProfileProblem::syntax:
      return "the profile is not valid TOML (line " + std::to_string(e.line) + ")";
    case client::ProfileProblem::required:
      what = "is missing";
      break;
    case client::ProfileProblem::wrong_type:
      what = "has the wrong type";
      break;
    case client::ProfileProblem::out_of_range:
      what = "is out of range";
      break;
    case client::ProfileProblem::not_a_choice:
      what = "is not one of the allowed values";
      break;
    case client::ProfileProblem::bad_format:
      what = "is malformed";
      break;
  }
  return "the profile's \"" + e.key + "\" " + what;
}

void apply_choices(client::Profile& profile, const TunnelChoices& choices) {
  if (choices.routing) {
    profile.routing = *choices.routing;
  }
  if (choices.path) {
    profile.data_path = *choices.path;
  }
  if (!choices.ways.empty()) {
    (void)client::use_ways(profile, choices.ways);
  }
  if (!choices.quic && profile.websocket) {
    profile.websocket->quic = false;
  }
  if (choices.way) {
    const auto ways = profile.ways();
    if (std::find(ways.begin(), ways.end(), *choices.way) != ways.end()) {
      profile.way = choices.way;
    }
  }
  if (choices.services) {
    profile.services = *choices.services;
  }
}

client::ClientSettings tunnel_settings(const client::Profile& profile) {
  auto settings = client::settings_from(profile);
  settings.ca_file.clear();
  return settings;
}

std::shared_ptr<core::TrafficShaping> tunnel_shaping(const client::Profile& profile,
                                                     const client::ClientSettings& settings) {
  if (profile.chosen() == client::Way::reality && profile.reality->shaping && settings.reality) {
    return core::make_shaping_reality(core::shaping_params(settings.reality->public_key));
  }
  return nullptr;
}

std::expected<std::string, std::string> profile_from_link(std::string_view link) {
  auto text = client::import_link::parse(link);
  if (!text) {
    return std::unexpected("not a Roommate import link (it starts with " + std::string(client::import_link::prefix) +
                           ")");
  }
  if (auto p = client::parse_profile(*text); !p) {
    return std::unexpected(profile_error_text(p.error()));
  }
  return *text;
}

const char* tunnel_end_text(core::Errc e) {
  if (e == core::Errc::auth_failed) {
    return "The server did not accept this profile. Your access was removed, or the import link is out of date. "
           "Ask whoever runs the server for a new link.";
  }
  return errc_text(e);
}

const char* transport_name(const client::StatusInfo& status, bool reality) {
  if (status.transport == core::transport::Use::quic) {
    return "quic";
  }
  return reality ? "reality" : "ws";
}

namespace {

// ": why the connection closed", with the number for errors whose words do not hold it.
std::string closed_words(std::span<const log::LogField> fields) {
  using client::WsClose;
  auto why = WsClose::none;
  int detail = 0;
  for (const auto& f : fields) {
    if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
      if (f.key == log::Field::reason) {
        why = static_cast<WsClose>(*i);
      } else if (f.key == log::Field::code) {
        detail = static_cast<int>(*i);
      }
    }
  }
  const auto words = client::close_text(why, detail);
  if (words.empty()) {
    return " by this device";
  }
  const bool told = detail == 0 || why == WsClose::upgrade_failed || why == WsClose::refused;
  return ": " + words + (told ? "" : " (code " + std::to_string(detail) + ')');
}

}

std::string tunnel_log_line(log::Event e, std::span<const log::LogField> fields) {
  std::string s = event_text(e);
  if (e == log::Event::client_disconnected) {
    return s + closed_words(fields);
  }
  for (const auto& f : fields) {
    if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
      if (f.key == log::Field::addr) {
        s += ' ' + core::Ipv4{static_cast<std::uint32_t>(*i)}.str();
      } else if (f.key == log::Field::code) {
        s += std::string(": ") + errc_text(static_cast<core::Errc>(*i));
      } else {
        s += std::string(" ") + field_name(f.key) + '=' + std::to_string(*i);
      }
    } else if (const auto* t = std::get_if<std::string_view>(&f.value)) {
      s += std::string(" ") + field_name(f.key) + '=' + std::string(*t);
    }
  }
  return s;
}

}
