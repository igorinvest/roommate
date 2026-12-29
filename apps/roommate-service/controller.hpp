#pragma once

#include <chrono>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/io/loop.hpp"
#include "protocol.hpp"
#include "saved_profile.hpp"
#include "tunnel_run.hpp"

namespace roommate::service {

// Decides when the VPN runs and with what, and says what the app is to show. Used on the service's loop only.
class Controller {
public:
  struct Listener {
    std::function<void(const State&)> state;
    std::function<void(const std::vector<Service>&)> services;
  };

  // `network_state`: see TunnelRun::start.
  Controller(core::Loop& loop, ProfileStore store, std::filesystem::path network_state, Listener listener);

  // Turns the VPN on if the user wants it to start with the computer.
  void start_with_computer();
  // The answer to every request but `watch` and `log`, or why it was not done.
  std::expected<void, std::string> handle(const Request& r);

  const State& state() const { return shown_; }
  std::vector<Service> services() const;
  std::vector<std::string> log_lines() const { return {log_.begin(), log_.end()}; }

private:
  using Done = std::expected<void, std::string>;

  Done connect();
  Done import_profile(const std::string& text);
  Done remove_profile();
  Done ask(bool again);
  Done change(const Request& r);
  Done select(const std::vector<std::string>& ids, bool on);
  void disconnect();

  void start_run();
  void run_ended(core::Errc why);
  void stop_run();
  void start_again_later();
  void ask_ended(core::Errc why);
  // Keeps what the server said it offers.
  void learn_ways(const std::string& ways);
  void learn_catalog(const core::proto::CatalogReply& c);
  // Whether what a run says is about the profile that is saved now.
  bool current(const std::string& profile) const { return saved_ && saved_->profile == profile; }

  bool save();
  void forget_session();
  void apply_saved();
  std::vector<std::string> chosen_services() const;
  void add_log(log::Level level, const std::string& line);
  void check_sleep();

  State make_state() const;
  void describe_profile(State& s) const;
  const char* phase() const;
  void publish();

  core::Loop& loop_;
  ProfileStore store_;
  std::filesystem::path network_state_;
  Listener listener_;

  std::optional<SavedProfile> saved_;
  // The saved profile with the user's choices in it.
  std::optional<client::Profile> profile_;

  // The user wants the VPN on. It may still be off: the last run is ending, or there is no network yet.
  bool wanted_ = false;
  std::unique_ptr<TunnelRun> run_;
  bool stopping_ = false;
  // What the current run came to.
  bool tried_ = false;
  bool was_connected_ = false;
  client::StatusInfo status_;
  core::Timer again_;
  unsigned failed_starts_ = 0;
  std::string ended_;
  bool ended_login_ = false;

  std::unique_ptr<TunnelRun> asking_;
  std::string asked_profile_;
  std::string ask_problem_;
  std::string ask_error_;
  std::optional<std::chrono::steady_clock::time_point> asked_at_;

  core::Timer sleep_check_;
  std::chrono::nanoseconds slept_{};
  std::deque<std::string> log_;
  State shown_;
};

}
