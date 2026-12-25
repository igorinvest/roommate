#include "status.hpp"

#include <algorithm>
#include <cstdio>
#include <map>

#include <glaze/glaze.hpp>

#include "config.hpp"
#include "control.hpp"
#include "exit_codes.hpp"
#include "json_out.hpp"
#include "proc.hpp"
#include "procnet.hpp"
#include "core/base/text.hpp"

namespace roommated {

LiveStatus live_status(std::time_t started, const UsageFile& usage,
                       const std::vector<roommate::server::UserTraffic>& traffic, std::uint64_t sessions,
                       std::uint64_t streams_open) {
  LiveStatus s;
  s.started = static_cast<std::int64_t>(started);
  s.month = usage.month;
  s.sessions = sessions;
  s.streams_open = streams_open;
  std::map<std::string, LiveUser> users;
  for (const auto& [name, b] : usage.total) {
    users[name].total = b;
  }
  for (const auto& [name, b] : usage.this_month) {
    users[name].month = b;
  }
  for (const auto& t : traffic) {
    users[t.user_id].connected = t.connected;
  }
  for (auto& [name, u] : users) {
    u.name = name;
    s.users.push_back(std::move(u));
  }
  return s;
}

std::string encode_live(const LiveStatus& s) {
  std::string out;
  (void)glz::write_json(s, out);
  return out;
}

std::optional<LiveStatus> decode_live(std::string_view json) {
  LiveStatus s;
  constexpr glz::opts opts{.null_terminated = false, .error_on_unknown_keys = false};
  if (glz::read<opts>(s, json)) {
    return std::nullopt;
  }
  return s;
}

namespace status_docs {

using roommate::admin::QuicDoc;
using roommate::admin::RealityDoc;
using roommate::admin::StatusDoc;
using roommate::admin::WebSocketDoc;
using UserDoc = roommate::admin::UserStatusDoc;

std::string service_state() {
  auto r = roommate::app::capture_any({"systemctl", "is-active", "roommated.service"});
  if (!r) {
    return "unknown";
  }
  auto s = std::string(roommate::core::trim(r->out));
  return s.empty() ? "unknown" : s;
}

std::string amount(std::uint64_t n) {
  const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  double v = static_cast<double>(n);
  int u = 0;
  while (v >= 1000.0 && u < 4) {
    v /= 1000.0;
    ++u;
  }
  char buf[32];
  std::snprintf(buf, sizeof(buf), u == 0 ? "%.0f %s" : "%.1f %s", v, units[u]);
  return buf;
}

std::string duration(std::int64_t s) {
  if (s < 3600) {
    return std::to_string(s / 60) + " min";
  }
  if (s < 86400) {
    return std::to_string(s / 3600) + " h " + std::to_string(s % 3600 / 60) + " min";
  }
  return std::to_string(s / 86400) + " d " + std::to_string(s % 86400 / 3600) + " h";
}

void print_text(const StatusDoc& d) {
  if (!d.configured) {
    std::printf("%s\n", d.error ? ("the configuration has an error: " + d.error->message).c_str()
                                : "no configuration; make one with: roommated setup");
  }
  std::printf("service:  %s%s\n", d.service.c_str(),
              d.running ? (", running for " + duration(d.uptime_s)).c_str() : ", not running");
  std::string ways;
  if (d.reality) {
    ways += "REALITY on TCP " + std::to_string(d.reality->port) + " (cover " + d.reality->cover + ")";
  }
  if (d.websocket) {
    ways += std::string(ways.empty() ? "" : ", ") + "WebSocket " +
            (d.websocket->domain.empty() ? d.websocket->listen : d.websocket->domain) + d.websocket->path;
  }
  if (d.quic) {
    ways += std::string(ways.empty() ? "" : ", ") + "QUIC on UDP " + std::to_string(d.quic->port);
  }
  if (d.configured) {
    std::printf("ways in:  %s\nrouting:  %s\n", ways.empty() ? "none" : ways.c_str(), d.routing.c_str());
  }
  const auto enabled = std::count_if(d.users.begin(), d.users.end(), [](const UserDoc& u) { return u.enabled; });
  std::printf("users:    %zu (%zd enabled), %llu session(s) now\n", d.users.size(), enabled,
              static_cast<unsigned long long>(d.sessions));
  for (const auto& u : d.users) {
    std::printf("  %-20s %-8s %s  this month: %s up, %s down\n", u.name.c_str(), u.enabled ? "enabled" : "disabled",
                u.connected > 0 ? "connected" : "         ", amount(u.month.up).c_str(), amount(u.month.down).c_str());
  }
  for (const auto& w : d.warnings) {
    std::printf("warning:  %s\n", w.c_str());
  }
  if (!d.advice.empty()) {
    std::printf("advice:   %s\n", d.advice.c_str());
  }
}

}

std::vector<std::string> taken_ports(const DaemonConfig& cfg) {
  const auto& set = cfg.server;
  std::vector<std::string> out;
  const auto check = [&out](roommate::core::Endpoint at, bool udp, const char* way, const char* key) {
    if (!roommate::app::port_taken(at, udp)) {
      return;
    }
    const auto port = at.port;
    const auto owner = roommate::app::port_owner(port, udp);
    if (owner == "roommated") {
      return;
    }
    out.push_back(std::string(udp ? "UDP" : "TCP") + " port " + std::to_string(port) + " is used by " +
                  (owner.empty() ? "another program" : owner) + ", and " + way + " needs it: stop that program, or change " +
                  key);
  };
  if (set.reality) {
    check(set.reality->listen, false, "REALITY", "reality.listen");
  }
  if (set.websocket && set.websocket->tls) {
    check(set.websocket->listen, false, "WebSocket", "websocket.address");
  }
  if (set.quic) {
    check(set.quic->listen, true, "QUIC", "quic.listen");
  }
  return out;
}

int status_command(const std::filesystem::path& config_path, int argc, char** argv) {
  using namespace status_docs;
  const bool as_json = json::take_flag(argc, argv);
  if (argc != 0) {
    std::fprintf(stderr, "usage: roommated [-c CONFIG] status [--json]\n");
    return roommate::app::exit_usage;
  }
  StatusDoc d;
  d.service = service_state();
  const auto now = std::time(nullptr);
  d.month = month_of(now);

  std::error_code ec;
  if (!std::filesystem::exists(config_path, ec)) {
    if (as_json) {
      json::print(d);
    } else {
      print_text(d);
    }
    return roommate::app::exit_ok;
  }
  auto loaded = load_config(config_path);
  if (!loaded) {
    d.error = json::ErrorBody{loaded.error().where, loaded.error().what, loaded.error().file};
    if (as_json) {
      json::print(d);
    } else {
      print_text(d);
    }
    return roommate::app::exit_config;
  }
  const DaemonConfig& cfg = *loaded;
  d.configured = true;
  const auto& set = cfg.server;
  if (set.reality) {
    d.reality = RealityDoc{set.reality->listen.port,
                           set.reality->target_host + ":" + std::to_string(set.reality->target_port),
                           set.reality->server_names.empty() ? std::string() : set.reality->server_names.front()};
  }
  if (set.websocket) {
    const auto& ws = *set.websocket;
    d.websocket = WebSocketDoc{ws.unix_path.empty() ? ws.listen.str() : "unix:" + ws.unix_path, ws.path, cfg.domain,
                               ws.tls.has_value()};
  }
  if (set.quic) {
    d.quic = QuicDoc{set.quic->listen.port};
  }
  d.advice = advice(cfg);
  d.routing = cfg.listed() ? "listed" : "full";

  if (auto problem = catalog_problem(cfg); !problem.empty()) {
    d.warnings.push_back(std::move(problem));
  }

  std::vector<User> users;
  if (auto u = load_users(cfg.users)) {
    users = std::move(*u);
  } else if (std::filesystem::exists(cfg.users, ec)) {
    d.warnings.push_back(u.error().text());
  }
  if (std::none_of(users.begin(), users.end(), [](const User& u) { return u.enabled; })) {
    d.warnings.push_back("no enabled user yet: add one so a device can connect");
  }

  std::optional<LiveStatus> live;
  if (!cfg.control.empty()) {
    const auto r = ask_server(cfg.control, "status", std::chrono::seconds(5));
    if (r.kind == ControlReply::Kind::replied && r.line.starts_with("ok ")) {
      live = decode_live(std::string_view(r.line).substr(3));
    } else if (r.kind == ControlReply::Kind::denied) {
      d.warnings.push_back(cfg.control.string() + " is not open to this account; run as root");
    } else if (r.kind == ControlReply::Kind::no_answer || r.kind == ControlReply::Kind::failed) {
      d.warnings.push_back("the server did not answer on " + cfg.control.string());
    }
  }
  if (!live) {
    const auto taken = taken_ports(cfg);
    d.warnings.insert(d.warnings.end(), taken.begin(), taken.end());
  }
  std::map<std::string, LiveUser> by_name;
  if (live) {
    d.running = true;
    d.started = live->started;
    d.uptime_s = std::max<std::int64_t>(0, static_cast<std::int64_t>(now) - live->started);
    d.sessions = live->sessions;
    d.streams_open = live->streams_open;
    for (auto& u : live->users) {
      by_name[u.name] = u;
    }
    if (live->month != d.month && !live->month.empty()) {
      d.month = live->month;
    }
  } else if (!cfg.usage.empty()) {
    if (auto file = load_usage(cfg.usage)) {
      for (const auto& [name, b] : file->total) {
        by_name[name].total = b;
      }
      if (file->month == d.month) {
        for (const auto& [name, b] : file->this_month) {
          by_name[name].month = b;
        }
      }
    } else {
      d.warnings.push_back(file.error().text());
    }
  }
  for (const auto& u : users) {
    UserDoc doc{u.id, u.enabled, 0, {}, {}};
    if (auto it = by_name.find(u.id); it != by_name.end()) {
      doc.connected = it->second.connected;
      doc.month = it->second.month;
      doc.total = it->second.total;
    }
    d.users.push_back(std::move(doc));
  }
  if (as_json) {
    json::print(d);
  } else {
    print_text(d);
  }
  return roommate::app::exit_ok;
}

}
