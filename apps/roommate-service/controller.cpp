#include "controller.hpp"

#include <algorithm>
#include <cstdio>
#include <set>
#include <utility>

#include "client/close_reason.hpp"
#include "core/base/crypto.hpp"
#include "kept_lists.hpp"
#include "system.hpp"

namespace roommate::service {

namespace {

constexpr std::size_t max_log_lines = 200;
constexpr auto ask_again_after = std::chrono::seconds{60};
constexpr auto sleep_check_every = std::chrono::seconds{5};
constexpr const char* no_network = "The server cannot be reached. Check your internet connection.";

constexpr const char* no_server = "There is no such server.";
constexpr const char* not_saved = "The change could not be saved.";

const char* name_of(client::Way w) { return w == client::Way::reality ? "REALITY" : "WebSocket"; }

std::string new_id() {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(core::crypto::random_u64()));
  return text;
}

}

Controller::Controller(core::Loop& loop, ProfileStore store, std::filesystem::path network_state, Listener listener)
    : loop_(loop),
      store_(std::move(store)),
      network_state_(std::move(network_state)),
      listener_(std::move(listener)),
      saved_(store_.load()),
      again_(loop),
      sleep_check_(loop),
      slept_(time_asleep()) {
  apply_saved();
  shown_ = make_state();
  sleep_check_.start(sleep_check_every, sleep_check_every, [this] { check_sleep(); });
}

void Controller::start_with_computer() {
  if (!saved_.servers.empty() && saved_.start_with_computer) {
    (void)connect();
  }
}

std::expected<void, std::string> Controller::handle(const Request& r) {
  switch (r.command) {
    case Command::connect:
      return connect();
    case Command::disconnect:
      disconnect();
      return {};
    case Command::import_profile:
      return import_profile(r.profile);
    case Command::remove_profile:
      return remove_profile(r.server);
    case Command::choose:
      return choose(r.server);
    case Command::use:
      return use(r.server, r.on);
    case Command::arrange:
      return arrange(r);
    case Command::ask:
      return ask(r.again);
    case Command::change:
      return change(r);
    case Command::select:
      return select(r.services, r.on);
    case Command::dismiss:
      ended_.clear();
      ended_login_ = false;
      publish();
      return {};
    case Command::watch:
    case Command::log:
    case Command::confirm:
      break;
  }
  return {};
}

// ---- Turning the VPN on and off

Controller::Done Controller::connect() {
  if (saved_.servers.empty()) {
    return std::unexpected("Add a profile first.");
  }
  if (!wanted_) {
    wanted_ = true;
    forget_session();
    // Otherwise the last run is still ending: run_ended starts the next one.
    if (!run_) {
      start_run();
    }
  }
  publish();
  return {};
}

void Controller::disconnect() {
  wanted_ = false;
  again_.stop();
  stop_run();
  publish();
}

void Controller::stop_run() {
  if (run_ && !stopping_) {
    stopping_ = true;
    run_->stop();
  }
}

void Controller::forget_session() {
  ended_.clear();
  ended_login_ = false;
  failed_starts_ = 0;
  status_ = {};
  server_status_.clear();
  was_connected_ = false;
}

std::vector<TunnelRun::Server> Controller::in_use() const {
  std::vector<TunnelRun::Server> out;
  for (const auto& s : saved_.servers) {
    if (s.on) {
      out.push_back({s.id, profile(s), s.takes_over});
    }
  }
  return out;
}

void Controller::start_run() {
  stopping_ = false;
  tried_ = false;
  std::map<std::string, std::string> about;
  for (const auto& s : saved_.servers) {
    about[s.id] = s.profile;
  }
  auto run = TunnelRun::start(
      loop_, in_use(), network_state_, store_.lists(),
      TunnelRun::Events{.status =
                            [this](const client::StatusInfo& s) {
                              status_ = s;
                              tried_ = tried_ || s.state != client::ClientState::stopped;
                              if (s.state == client::ClientState::connected) {
                                was_connected_ = true;
                                failed_starts_ = 0;
                              }
                              publish();
                            },
                        .server_status =
                            [this](const std::string& id, const client::StatusInfo& s) {
                              server_status_[id] = s;
                              publish();
                            },
                        .catalog =
                            [this, about](const std::string& id, const core::proto::CatalogReply& c) {
                              if (auto* s = find(id, about.at(id))) {
                                learn_catalog(*s, c);
                              }
                            },
                        .ways =
                            [this, about](const std::string& id, const std::string& ways) {
                              if (auto* s = find(id, about.at(id)); s != nullptr && !stopping_) {
                                learn_ways(*s, ways);
                              }
                            },
                        .log = [this](log::Level level, const std::string& line) { add_log(level, line); },
                        .ended = [this](core::Errc why) { run_ended(why); }});
  if (!run) {
    wanted_ = false;
    ended_ = run.error();
    return;
  }
  run_ = std::move(*run);
}

void Controller::run_ended(core::Errc why) {
  run_.reset();
  const bool on_request = std::exchange(stopping_, false);
  if (wanted_ && on_request) {
    status_ = {};
    server_status_.clear();
    was_connected_ = false;
    start_run();
  } else if (wanted_ && !tried_) {
    start_again_later();
  } else if (wanted_) {
    wanted_ = false;
    ended_ = why == core::Errc::ok ? "The VPN stopped." : app::tunnel_end_text(why);
    ended_login_ = why == core::Errc::auth_failed;
  }
  publish();
}

// Without a network the client ends before it tries to connect, as when the computer has just been switched on.
void Controller::start_again_later() {
  ++failed_starts_;
  again_.start(std::chrono::seconds{std::min(failed_starts_ * 2, 10u)}, [this] {
    if (wanted_ && !run_) {
      start_run();
      publish();
    }
  });
}

void Controller::check_sleep() {
  const auto now = time_asleep();
  if (now - std::exchange(slept_, now) > std::chrono::seconds{2} && run_) {
    run_->woke();
  }
}

// ---- The profile

Controller::Done Controller::import_profile(const std::string& text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  std::string profile = first == std::string::npos ? "" : text.substr(first);
  if (profile.starts_with("roommate://")) {
    auto from_link = app::profile_from_link(profile.substr(0, profile.find_last_not_of(" \t\r\n") + 1));
    if (!from_link) {
      return std::unexpected(from_link.error());
    }
    profile = std::move(*from_link);
  }
  const auto parsed = client::parse_profile(profile);
  if (!parsed) {
    return std::unexpected(app::profile_error_text(parsed.error()));
  }
  // The same server, by its address in the profile or by one it told about: the new profile replaces the old one.
  const auto same = [&](const SavedServer& s) {
    const auto is = [&](const client::Profile& p) {
      return p.server() == parsed->server() && p.port() == parsed->port();
    };
    const auto own = client::parse_profile(s.profile);
    return is(this->profile(s)) || (own && is(*own));
  };
  std::string id;
  const bool saved = changed([&](Saved& all) {
    auto it = std::find_if(all.servers.begin(), all.servers.end(), same);
    if (it == all.servers.end()) {
      const auto on = static_cast<std::size_t>(
          std::count_if(all.servers.begin(), all.servers.end(), [](const SavedServer& s) { return s.on; }));
      it = all.servers.insert(it, SavedServer{});
      it->id = new_id();
      it->on = on < client::most_servers;
    }
    it->profile = profile;
    it->choices = {};
    it->catalog.clear();
    id = it->id;
  });
  if (!saved) {
    return std::unexpected("The profile could not be saved.");
  }
  chosen_ = id;
  forget_session();
  asked_at_.erase(id);
  ask_error_.clear();
  stop_run();  // if the VPN is on, the next run uses the new profile
  listener_.services(services());
  publish();
  return {};
}

Controller::Done Controller::remove_profile(const std::string& id) {
  if (find(id) == nullptr) {
    return std::unexpected(no_server);
  }
  const bool last = saved_.servers.size() == 1;
  if (last) {
    if (!store_.remove()) {
      return std::unexpected("The profile could not be removed.");
    }
    disconnect();
    saved_ = {};
    apply_saved();
    log_.clear();
  } else {
    const bool removed = changed([&id](Saved& all) {
      std::erase_if(all.servers, [&id](const SavedServer& s) { return s.id == id; });
      if (std::none_of(all.servers.begin(), all.servers.end(), [](const SavedServer& s) { return s.on; })) {
        all.servers.front().on = true;
      }
    });
    if (!removed) {
      return std::unexpected("The profile could not be removed.");
    }
    app::KeptLists(store_.lists()).forget(id);
    stop_run();
  }
  forget_session();
  asked_at_.erase(id);
  ask_error_.clear();
  listener_.services(services());
  publish();
  return {};
}

bool Controller::changed(const std::function<void(Saved&)>& change) {
  auto next = saved_;
  change(next);
  if (!store_.save(next)) {
    return false;
  }
  saved_ = std::move(next);
  apply_saved();
  return true;
}

void Controller::apply_saved() {
  profiles_.clear();
  for (const auto& s : saved_.servers) {
    auto p = client::parse_profile(s.profile);  // checked when it was added or read
    app::apply_choices(*p, s.choices);
    profiles_.emplace(s.id, std::move(*p));
  }
}

SavedServer* Controller::find(const std::string& id) {
  const auto it =
      std::find_if(saved_.servers.begin(), saved_.servers.end(), [&id](const SavedServer& s) { return s.id == id; });
  return it == saved_.servers.end() ? nullptr : &*it;
}

SavedServer* Controller::find(const std::string& id, const std::string& profile) {
  auto* s = find(id);
  return s != nullptr && s->profile == profile ? s : nullptr;
}

const SavedServer* Controller::chosen() const {
  for (const auto& s : saved_.servers) {
    if (s.id == chosen_) {
      return &s;
    }
  }
  return saved_.servers.empty() ? nullptr : &saved_.servers.front();
}

// ---- Several servers

Controller::Done Controller::choose(const std::string& id) {
  if (find(id) == nullptr) {
    return std::unexpected(no_server);
  }
  if (chosen()->id != id) {
    chosen_ = id;
    ask_error_.clear();
    listener_.services(services());
    publish();
  }
  return {};
}

Controller::Done Controller::use(const std::string& id, bool on) {
  const auto* s = find(id);
  if (s == nullptr) {
    return std::unexpected(no_server);
  }
  if (s->on == on) {
    return {};
  }
  const auto now = in_use().size();
  if (on && now >= client::most_servers) {
    return std::unexpected("At most " + std::to_string(client::most_servers) + " servers can be on.");
  }
  if (!on && now == 1) {
    return std::unexpected("At least one server stays on.");
  }
  if (!changed([&](Saved& all) {
        for (auto& each : all.servers) {
          each.on = each.id == id ? on : each.on;
        }
      })) {
    return std::unexpected(not_saved);
  }
  if (wanted_) {
    forget_session();
  }
  stop_run();
  publish();
  return {};
}

Controller::Done Controller::arrange(const Request& r) {
  if (find(r.server) == nullptr) {
    return std::unexpected(no_server);
  }
  const bool saved = changed([&r](Saved& all) {
    auto& list = all.servers;
    const auto it = std::find_if(list.begin(), list.end(), [&r](const SavedServer& s) { return s.id == r.server; });
    it->takes_over = r.takes_over.value_or(it->takes_over);
    const auto from = static_cast<std::int64_t>(it - list.begin());
    const auto to = std::clamp<std::int64_t>(from + r.by, 0, static_cast<std::int64_t>(list.size()) - 1);
    auto moved = std::move(*it);
    list.erase(it);
    list.insert(list.begin() + to, std::move(moved));
  });
  if (!saved) {
    return std::unexpected(not_saved);
  }
  if (run_ && !stopping_) {
    run_->arrange(in_use());
  }
  publish();
  return {};
}

// ---- What the server offers

Controller::Done Controller::ask(bool again) {
  // While the VPN is on, the tunnel tells.
  const auto* s = chosen();
  if (s == nullptr || wanted_ || run_ || asking_) {
    return {};
  }
  const auto at = asked_at_.find(s->id);
  if (!again && at != asked_at_.end() && std::chrono::steady_clock::now() - at->second < ask_again_after) {
    return {};
  }
  ask_error_.clear();
  ask_problem_.clear();
  asked_ = s->id;
  asked_profile_ = s->profile;
  auto run = TunnelRun::ask(loop_, {s->id, profile(*s), true},
                            TunnelRun::Events{.status =
                                                  [this](const client::StatusInfo& now) {
                                                    if (auto text = client::close_text(now.closed, now.closed_detail);
                                                        !text.empty()) {
                                                      ask_problem_ = std::move(text);
                                                    }
                                                  },
                                              .server_status = [](const std::string&, const client::StatusInfo&) {},
                                              .catalog =
                                                  [this](const std::string& id, const core::proto::CatalogReply& c) {
                                                    if (auto* about = find(id, asked_profile_)) {
                                                      learn_catalog(*about, c);
                                                    }
                                                  },
                                              .ways =
                                                  [this](const std::string& id, const std::string& ways) {
                                                    if (auto* about = find(id, asked_profile_)) {
                                                      learn_ways(*about, ways);
                                                    }
                                                  },
                                              .log = [](log::Level, const std::string&) {},
                                              .ended = [this](core::Errc why) { ask_ended(why); }});
  if (run) {
    asking_ = std::move(*run);
  } else {
    ask_error_ = run.error();
  }
  publish();
  return {};
}

void Controller::ask_ended(core::Errc why) {
  asking_.reset();
  if (why == core::Errc::ok && find(asked_, asked_profile_) != nullptr) {
    asked_at_[asked_] = std::chrono::steady_clock::now();
  }
  if (const auto* now = chosen(); now == nullptr || now->id != asked_ || now->profile != asked_profile_) {
    (void)ask(false);  // the answer was about another profile
  } else if (why == core::Errc::ok) {
  } else if (why == core::Errc::auth_failed) {
    ask_error_ = app::tunnel_end_text(why);
  } else if (why == core::Errc::socket) {
    ask_error_ = no_network;
  } else {
    ask_error_ = ask_problem_.empty() ? "The server did not answer." : ask_problem_;
  }
  publish();
}

void Controller::learn_ways(SavedServer& s, const std::string& ways) {
  if (ways == s.choices.ways) {
    return;
  }
  // The way in used now stays the choice, also when the server has more of them.
  if (!s.choices.way) {
    s.choices.way = profile(s).chosen();
  }
  s.choices.ways = ways;
  (void)store_.save(saved_);
  apply_saved();
  publish();
}

void Controller::learn_catalog(SavedServer& server, const core::proto::CatalogReply& c) {
  std::vector<SavedServer::Offered> offered;
  offered.reserve(c.services.size());
  for (const auto& s : c.services) {
    offered.push_back({s.id, s.name, s.selected});
  }
  if (offered == server.catalog) {
    return;
  }
  server.catalog = std::move(offered);
  (void)store_.save(saved_);
  if (&server == chosen()) {
    listener_.services(services());
  }
  publish();
}

// ---- The user's choices

Controller::Done Controller::change(const Request& r) {
  const auto* s = chosen();
  if (s == nullptr) {
    return std::unexpected("Add a profile first.");
  }
  const auto ways = profile(*s).ways();
  if (r.way && std::find(ways.begin(), ways.end(), *r.way) == ways.end()) {
    return std::unexpected(std::string("This server does not offer ") + name_of(*r.way) + '.');
  }
  const auto at = s - saved_.servers.data();
  const bool saved = changed([&r, at](Saved& all) {
    auto& c = all.servers[static_cast<std::size_t>(at)].choices;
    c.routing = r.routing ? r.routing : c.routing;
    c.path = r.path ? r.path : c.path;
    c.way = r.way ? r.way : c.way;
    c.quic = r.quic.value_or(c.quic);
    all.start_with_computer = r.start_with_computer.value_or(all.start_with_computer);
  });
  if (!saved) {
    return std::unexpected(not_saved);
  }
  if ((r.routing || r.path || r.way || r.quic) && chosen()->on) {
    if (wanted_) {
      forget_session();
    }
    stop_run();  // the next run uses the new settings
  }
  publish();
  return {};
}

Controller::Done Controller::select(const std::vector<std::string>& ids, bool on) {
  auto* s = chosen();
  if (s == nullptr) {
    return std::unexpected("Add a profile first.");
  }
  const std::set<std::string> changed(ids.begin(), ids.end());
  const auto now = chosen_services(*s);
  const std::set<std::string> before(now.begin(), now.end());
  std::vector<std::string> chosen;
  for (const auto& offered : s->catalog) {
    if (changed.contains(offered.id) ? on : before.contains(offered.id)) {
      chosen.push_back(offered.id);
    }
  }
  // To the server, no choice means its own.
  if (chosen.empty()) {
    return std::unexpected("At least one service stays on.");
  }
  auto old = std::exchange(s->choices.services, chosen);
  if (!store_.save(saved_)) {
    s->choices.services = std::move(old);
    return std::unexpected(not_saved);
  }
  apply_saved();
  if (run_) {
    run_->select(s->id, std::move(chosen));
  }
  listener_.services(services());
  return {};
}

std::vector<std::string> Controller::chosen_services(const SavedServer& server) const {
  std::vector<std::string> out;
  const auto& kept = profile(server).services;
  const std::set<std::string> chosen(kept.begin(), kept.end());
  for (const auto& s : server.catalog) {
    if (chosen.empty() ? s.selected : chosen.contains(s.id)) {
      out.push_back(s.id);
    }
  }
  return out;
}

std::vector<Service> Controller::services() const {
  std::vector<Service> out;
  const auto* server = chosen();
  if (server == nullptr) {
    return out;
  }
  const auto now = chosen_services(*server);
  const std::set<std::string> on(now.begin(), now.end());
  out.reserve(server->catalog.size());
  for (const auto& s : server->catalog) {
    out.push_back({s.id, s.name, on.contains(s.id)});
  }
  return out;
}

// ---- What the app shows

void Controller::add_log(log::Level level, const std::string& line) {
  if (level == log::Level::debug) {
    return;
  }
  std::fprintf(stderr, "%s\n", line.c_str());
  log_.push_back(time_of_day() + ' ' + line);
  if (log_.size() > max_log_lines) {
    log_.pop_front();
  }
}

const char* Controller::phase() const {
  if (saved_.servers.empty()) {
    return "no-profile";
  }
  if (!wanted_) {
    return run_ ? "disconnecting" : "disconnected";
  }
  if (run_ && !stopping_) {
    if (status_.state == client::ClientState::connected) {
      return "connected";
    }
    if (was_connected_) {
      return "reconnecting";
    }
  }
  return "connecting";
}

State Controller::make_state() const {
  State s;
  s.phase = phase();
  s.ended = ended_;
  s.ended_login = ended_login_;
  if (const auto* server = chosen()) {
    describe_profile(s, *server);
  }
  s.most_on = static_cast<int>(client::most_servers);
  const SavedServer* first = nullptr;
  std::size_t on = 0;
  for (const auto& server : saved_.servers) {
    s.servers.push_back(describe_server(server));
    if (server.on && on++ == 0) {
      first = &server;
    }
  }
  if (s.phase == "connected" && on == 1) {
    s.transport = app::transport_name(status_, profile(*first).chosen() == client::Way::reality);
  }
  // A first failure is not shown: the next attempt often works.
  if (s.phase == "connecting" || s.phase == "reconnecting") {
    if (failed_starts_ >= 2) {
      s.problem = no_network;
    } else if (status_.attempt >= 2) {
      s.problem = client::close_text(status_.closed, status_.closed_detail);
    } else if (on > 1 && std::none_of(s.servers.begin(), s.servers.end(),
                                      [](const ServerState& each) { return each.on && !each.lost; })) {
      s.problem = "None of your servers can be reached.";
    }
  }
  s.asking = asking_ != nullptr;
  s.ask_error = ask_error_;
  return s;
}

ServerState Controller::describe_server(const SavedServer& s) const {
  const auto& p = profile(s);
  ServerState out{.id = s.id,
                  .name = p.server() + (p.port() == 443 ? "" : ':' + std::to_string(p.port())),
                  .on = s.on,
                  .takes_over = s.takes_over,
                  .known = !s.catalog.empty() || (p.offers && p.offers->everything),
                  .everything = p.routing == client::Routing::full,
                  .words = {},
                  .lost = false};
  const auto it = server_status_.find(s.id);
  if (!s.on || !wanted_ || !run_ || it == server_status_.end()) {
    return out;
  }
  const auto& now = it->second;
  switch (now.state) {
    case client::ClientState::connected:
      out.words = "Connected";
      break;
    case client::ClientState::connecting:
      out.words = "Connecting…";
      break;
    case client::ClientState::reconnecting:
      out.words = client::close_text(now.closed, now.closed_detail);
      out.words = out.words.empty() ? "Reconnecting…" : out.words;
      out.lost = now.attempt >= 2;
      break;
    case client::ClientState::stopped:
      out.lost = now.error != core::Errc::ok;
      out.words = out.lost ? app::tunnel_end_text(now.error) : "Not needed now: a server above carries everything";
      break;
  }
  return out;
}

void Controller::describe_profile(State& s, const SavedServer& saved) const {
  const auto& p = profile(saved);
  const auto& c = saved.choices;
  const auto ways = p.ways();
  s.chosen = saved.id;
  s.server = p.server();
  s.port = p.port();
  s.way = client::way_name(p.chosen());
  for (const auto w : ways) {
    s.ways.emplace_back(client::way_name(w));
  }
  if (c.way && std::find(ways.begin(), ways.end(), *c.way) == ways.end()) {
    s.lost_way = client::way_name(*c.way);
  }
  s.routing = p.routing == client::Routing::full ? "full" : "listed";
  s.told = !c.ways.empty();
  if (p.offers) {
    s.offers_streams = p.offers->streams;
    s.offers_everything = p.offers->everything;
  }
  const bool no_streams = p.offers && !p.offers->streams;
  s.path = no_streams || p.data_path == client::DataPath::packet ? "tunnel" : "streams";
  s.lost_streams = no_streams && c.path == client::DataPath::stream;
  s.quic = c.quic;
  s.quic_offered = p.chosen() == client::Way::websocket && p.websocket && p.websocket->quic_offered;
  s.start_with_computer = saved_.start_with_computer;
}

void Controller::publish() {
  auto now = make_state();
  if (now != shown_) {
    shown_ = std::move(now);
    listener_.state(shown_);
  }
}

}
