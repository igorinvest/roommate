#include "controller.hpp"

#include <algorithm>
#include <cstdio>
#include <set>
#include <utility>

#include "client/close_reason.hpp"
#include "system.hpp"

namespace roommate::service {

namespace {

constexpr std::size_t max_log_lines = 200;
constexpr auto ask_again_after = std::chrono::seconds{60};
constexpr auto sleep_check_every = std::chrono::seconds{5};
constexpr const char* no_network = "The server cannot be reached. Check your internet connection.";

const char* name_of(client::Way w) { return w == client::Way::reality ? "REALITY" : "WebSocket"; }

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
  if (saved_ && saved_->start_with_computer) {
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
      return remove_profile();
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
  if (!saved_) {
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
  was_connected_ = false;
}

void Controller::start_run() {
  stopping_ = false;
  tried_ = false;
  auto run = TunnelRun::start(
      loop_, *profile_, TunnelRun::Kind::tunnel, network_state_,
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
                        .catalog =
                            [this, about = saved_->profile](const core::proto::CatalogReply& c) {
                              if (current(about)) {
                                learn_catalog(c);
                              }
                            },
                        .ways =
                            [this, about = saved_->profile](const std::string& ways) {
                              if (current(about) && !stopping_) {
                                learn_ways(ways);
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
  if (const auto parsed = client::parse_profile(profile); !parsed) {
    return std::unexpected(app::profile_error_text(parsed.error()));
  }
  auto before = std::exchange(saved_, SavedProfile{.profile = profile, .choices = {}, .catalog = {}});
  if (!save()) {
    saved_ = std::move(before);
    return std::unexpected("The profile could not be saved.");
  }
  apply_saved();
  forget_session();
  asked_at_.reset();
  ask_error_.clear();
  stop_run();  // if the VPN is on, the next run uses the new profile
  listener_.services(services());
  publish();
  return {};
}

Controller::Done Controller::remove_profile() {
  if (!store_.remove()) {
    return std::unexpected("The profile could not be removed.");
  }
  disconnect();
  saved_.reset();
  apply_saved();
  forget_session();
  asked_at_.reset();
  ask_error_.clear();
  log_.clear();
  listener_.services({});
  publish();
  return {};
}

bool Controller::save() { return store_.save(*saved_); }

void Controller::apply_saved() {
  profile_.reset();
  if (!saved_) {
    return;
  }
  if (auto p = client::parse_profile(saved_->profile)) {
    app::apply_choices(*p, saved_->choices);
    profile_ = std::move(*p);
  } else {
    saved_.reset();
  }
}

// ---- What the server offers

Controller::Done Controller::ask(bool again) {
  // While the VPN is on, the tunnel tells.
  if (!saved_ || wanted_ || run_ || asking_) {
    return {};
  }
  if (!again && asked_at_ && std::chrono::steady_clock::now() - *asked_at_ < ask_again_after) {
    return {};
  }
  ask_error_.clear();
  ask_problem_.clear();
  asked_profile_ = saved_->profile;
  auto run = TunnelRun::start(loop_, *profile_, TunnelRun::Kind::ask, network_state_,
                              TunnelRun::Events{.status =
                                                    [this](const client::StatusInfo& s) {
                                                      if (auto text = client::close_text(s.closed, s.closed_detail);
                                                          !text.empty()) {
                                                        ask_problem_ = std::move(text);
                                                      }
                                                    },
                                                .catalog =
                                                    [this](const core::proto::CatalogReply& c) {
                                                      if (current(asked_profile_)) {
                                                        learn_catalog(c);
                                                      }
                                                    },
                                                .ways =
                                                    [this](const std::string& ways) {
                                                      if (current(asked_profile_)) {
                                                        learn_ways(ways);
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
  if (!current(asked_profile_)) {
    (void)ask(true);  // the answer was about another profile
  } else if (why == core::Errc::ok) {
    asked_at_ = std::chrono::steady_clock::now();
  } else if (why == core::Errc::auth_failed) {
    ask_error_ = app::tunnel_end_text(why);
  } else if (why == core::Errc::socket) {
    ask_error_ = no_network;
  } else {
    ask_error_ = ask_problem_.empty() ? "The server did not answer." : ask_problem_;
  }
  publish();
}

void Controller::learn_ways(const std::string& ways) {
  if (ways == saved_->choices.ways) {
    return;
  }
  // The way in used now stays the choice, also when the server has more of them.
  if (!saved_->choices.way) {
    saved_->choices.way = profile_->chosen();
  }
  saved_->choices.ways = ways;
  (void)save();
  apply_saved();
  publish();
}

void Controller::learn_catalog(const core::proto::CatalogReply& c) {
  std::vector<SavedProfile::Offered> offered;
  offered.reserve(c.services.size());
  for (const auto& s : c.services) {
    offered.push_back({s.id, s.name, s.selected});
  }
  if (offered == saved_->catalog) {
    return;
  }
  saved_->catalog = std::move(offered);
  (void)save();
  listener_.services(services());
}

// ---- The user's choices

Controller::Done Controller::change(const Request& r) {
  if (!saved_) {
    return std::unexpected("Add a profile first.");
  }
  const auto ways = profile_->ways();
  if (r.way && std::find(ways.begin(), ways.end(), *r.way) == ways.end()) {
    return std::unexpected(std::string("This server does not offer ") + name_of(*r.way) + '.');
  }
  const auto before = *saved_;
  auto& c = saved_->choices;
  c.routing = r.routing ? r.routing : c.routing;
  c.path = r.path ? r.path : c.path;
  c.way = r.way ? r.way : c.way;
  c.quic = r.quic.value_or(c.quic);
  saved_->start_with_computer = r.start_with_computer.value_or(saved_->start_with_computer);
  if (!save()) {
    saved_ = before;
    return std::unexpected("The change could not be saved.");
  }
  apply_saved();
  if (r.routing || r.path || r.way || r.quic) {
    if (wanted_) {
      forget_session();
    }
    stop_run();  // the next run uses the new settings
  }
  publish();
  return {};
}

Controller::Done Controller::select(const std::vector<std::string>& ids, bool on) {
  if (!saved_) {
    return std::unexpected("Add a profile first.");
  }
  const std::set<std::string> changed(ids.begin(), ids.end());
  const auto now = chosen_services();
  const std::set<std::string> before(now.begin(), now.end());
  std::vector<std::string> chosen;
  for (const auto& s : saved_->catalog) {
    if (changed.contains(s.id) ? on : before.contains(s.id)) {
      chosen.push_back(s.id);
    }
  }
  // To the server, no choice means its own.
  if (chosen.empty()) {
    return std::unexpected("At least one service stays on.");
  }
  auto old = std::exchange(saved_->choices.services, chosen);
  if (!save()) {
    saved_->choices.services = std::move(old);
    return std::unexpected("The change could not be saved.");
  }
  apply_saved();
  if (run_) {
    run_->select(std::move(chosen));
  }
  listener_.services(services());
  return {};
}

std::vector<std::string> Controller::chosen_services() const {
  std::vector<std::string> out;
  if (!saved_) {
    return out;
  }
  const std::set<std::string> chosen(profile_->services.begin(), profile_->services.end());
  for (const auto& s : saved_->catalog) {
    if (chosen.empty() ? s.selected : chosen.contains(s.id)) {
      out.push_back(s.id);
    }
  }
  return out;
}

std::vector<Service> Controller::services() const {
  std::vector<Service> out;
  if (!saved_) {
    return out;
  }
  const auto now = chosen_services();
  const std::set<std::string> on(now.begin(), now.end());
  out.reserve(saved_->catalog.size());
  for (const auto& s : saved_->catalog) {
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
  if (!saved_) {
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
  if (saved_) {
    describe_profile(s);
  }
  if (s.phase == "connected") {
    s.transport = app::transport_name(status_, profile_->chosen() == client::Way::reality);
  }
  // A first failure is not shown: the next attempt often works.
  if (s.phase == "connecting" || s.phase == "reconnecting") {
    if (failed_starts_ >= 2) {
      s.problem = no_network;
    } else if (status_.attempt >= 2) {
      s.problem = client::close_text(status_.closed, status_.closed_detail);
    }
  }
  s.asking = asking_ != nullptr;
  s.ask_error = ask_error_;
  return s;
}

void Controller::describe_profile(State& s) const {
  const auto& p = *profile_;
  const auto& c = saved_->choices;
  const auto ways = p.ways();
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
  s.start_with_computer = saved_->start_with_computer;
}

void Controller::publish() {
  auto now = make_state();
  if (now != shown_) {
    shown_ = std::move(now);
    listener_.state(shown_);
  }
}

}
