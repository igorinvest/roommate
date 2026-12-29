#include "tunnel_run.hpp"

#include "messages.hpp"
#include "tunnel_setup.hpp"

namespace roommate::service {

namespace {

constexpr unsigned ask_seconds = 15;

}

TunnelRun::TunnelRun(core::Loop& loop, Events events)
    : loop_(loop), events_(std::make_shared<const Events>(std::move(events))), alive_(lifetime_.watch()) {}

TunnelRun::~TunnelRun() {
  lifetime_.end();
  if (thread_.joinable()) {
    client_->stop();
    thread_.join();
  }
}

void TunnelRun::clean_up_after_crash(const std::filesystem::path& state) {
  const NetworkLock lock(state);
  if (lock.held()) {
    undo_network_changes(state);
  }
}

std::expected<std::unique_ptr<TunnelRun>, std::string> TunnelRun::start(core::Loop& loop,
                                                                        const client::Profile& profile, Kind kind,
                                                                        const std::filesystem::path& state,
                                                                        Events events) {
  std::unique_ptr<TunnelRun> run(new TunnelRun(loop, std::move(events)));
  auto settings = app::tunnel_settings(profile);
  if (kind == Kind::ask) {
    settings.catalog_only = true;
    settings.time_limit_s = ask_seconds;
  } else {
    run->lock_ = std::make_unique<NetworkLock>(state);
    if (!run->lock_->held()) {
      return std::unexpected("Another Roommate client is running on this computer. Stop it first.");
    }
    undo_network_changes(state);
  }
  auto shaping = app::tunnel_shaping(profile, settings);
  auto client = client::Client::create(std::move(settings), tunnel_platform(state, kind == Kind::ask),
                                       run->callbacks(profile), shaping);
  if (!client) {
    return std::unexpected(app::errc_text(client.error()));
  }
  run->client_ = std::move(*client);
  run->thread_ =
      std::thread([raw = run.get(), kind, state] { raw->run(kind == Kind::tunnel ? state : std::filesystem::path{}); });
  return run;
}

client::ClientCallbacks TunnelRun::callbacks(const client::Profile& profile) {
  client::ClientCallbacks cb;
  cb.on_status = [this](const client::StatusInfo& s) { report([e = events_, s] { e->status(s); }); };
  cb.on_catalog = [this](const core::proto::CatalogReply& c) { report([e = events_, c] { e->catalog(c); }); };
  cb.on_ways = [this, profile](const core::proto::Ways& told) {
    if (auto text = client::learned_ways(told, profile)) {
      report([e = events_, text = std::move(*text)] { e->ways(text); });
    }
  };
  cb.log = [this](log::Level level, log::Event event, std::span<const log::LogField> fields) {
    report([e = events_, level, line = app::tunnel_log_line(event, fields)] { e->log(level, line); });
  };
  return cb;
}

void TunnelRun::run(const std::filesystem::path& state) {
  const auto result = client_->run();
  if (!state.empty()) {
    undo_network_changes(state);
  }
  report([e = events_, why = result ? core::Errc::ok : result.error()] { e->ended(why); });
}

void TunnelRun::report(std::function<void()> call) {
  loop_.post([alive = alive_, call = std::move(call)] {
    if (alive) {
      call();
    }
  });
}

}
