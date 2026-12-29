#include "tunnel_run.hpp"

#include "messages.hpp"
#include "tunnel_setup.hpp"

namespace roommate::service {

namespace {

constexpr unsigned ask_seconds = 15;

}

TunnelRun::TunnelRun(core::Loop& loop, std::vector<Server> servers, app::KeptLists lists, Events events)
    : loop_(loop),
      servers_(std::move(servers)),
      lists_(std::move(lists)),
      events_(std::make_shared<const Events>(std::move(events))),
      alive_(lifetime_.watch()) {}

TunnelRun::~TunnelRun() {
  lifetime_.end();
  if (thread_.joinable()) {
    stop();
    thread_.join();
  }
}

void TunnelRun::clean_up_after_crash(const std::filesystem::path& state) {
  const NetworkLock lock(state);
  if (lock.held()) {
    undo_network_changes(state);
  }
}

std::expected<std::unique_ptr<TunnelRun>, std::string> TunnelRun::start(core::Loop& loop, std::vector<Server> servers,
                                                                        const std::filesystem::path& state,
                                                                        const std::filesystem::path& lists,
                                                                        Events events) {
  std::unique_ptr<TunnelRun> run(new TunnelRun(loop, std::move(servers), app::KeptLists(lists), std::move(events)));
  run->lock_ = std::make_unique<NetworkLock>(state);
  if (!run->lock_->held()) {
    return std::unexpected("Another Roommate client is running on this computer. Stop it first.");
  }
  undo_network_changes(state);
  return begin(std::move(run), state);
}

std::expected<std::unique_ptr<TunnelRun>, std::string> TunnelRun::ask(core::Loop& loop, Server server, Events events) {
  return begin(
      std::unique_ptr<TunnelRun>(new TunnelRun(loop, {std::move(server)}, app::KeptLists({}), std::move(events))), {});
}

// Without a `state` it only asks.
std::expected<std::unique_ptr<TunnelRun>, std::string> TunnelRun::begin(std::unique_ptr<TunnelRun> run,
                                                                        const std::filesystem::path& state) {
  if (const auto failed = run->create(state)) {
    return std::unexpected(app::errc_text(*failed));
  }
  run->thread_ = std::thread([raw = run.get(), state] { raw->run(state); });
  return run;
}

std::optional<core::Errc> TunnelRun::create(const std::filesystem::path& state) {
  const bool only_ask = state.empty();
  auto parts = network_parts(state, only_ask ? 0 : servers_.size());
  std::vector<client::ServerSetup> setups;
  for (const auto& s : servers_) {
    setups.push_back(app::server_setup(s.profile, s.takes_over, lists_.read(s.id)));
    if (!only_ask) {
      setups.back().protect = parts.protect[setups.size() - 1];
    }
  }
  if (setups.size() != 1) {
    client::SeveralCallbacks cb;
    cb.on_status = [this](const client::StatusInfo& s) { report([e = events_, s] { e->status(s); }); };
    cb.on_server = [this](std::size_t i, const client::StatusInfo& s) { tell_status(i, s); };
    cb.on_list = [this](std::size_t i, const core::proto::CatalogReply& list) { tell_list(i, list); };
    cb.on_ways = [this](std::size_t i, const core::proto::Ways& told) { tell_ways(i, told); };
    cb.log = [this](std::size_t i, log::Level level, log::Event e, std::span<const log::LogField> fields) {
      tell_log(servers_[i].profile.server() + ": ", level, e, fields);
    };
    auto made = client::SeveralServers::create(std::move(setups), std::move(parts.platform), std::move(cb));
    if (!made) {
      return made.error();
    }
    several_ = std::move(*made);
    return std::nullopt;
  }
  auto& one = setups.front();
  one.settings.catalog_only = only_ask;
  one.settings.time_limit_s = only_ask ? ask_seconds : 0;
  parts.platform.protect = std::move(one.protect);
  client::ClientCallbacks cb;
  cb.on_status = [this](const client::StatusInfo& s) {
    tell_status(0, s);
    report([e = events_, s] { e->status(s); });
  };
  cb.on_catalog = [this](const core::proto::CatalogReply& list) { tell_list(0, list); };
  cb.on_ways = [this](const core::proto::Ways& told) { tell_ways(0, told); };
  cb.log = [this](log::Level level, log::Event e, std::span<const log::LogField> fields) {
    tell_log("", level, e, fields);
  };
  auto made = client::Client::create(std::move(one.settings), std::move(parts.platform), std::move(cb), one.shaping);
  if (!made) {
    return made.error();
  }
  client_ = std::move(*made);
  return std::nullopt;
}

void TunnelRun::tell_status(std::size_t i, const client::StatusInfo& s) {
  report([e = events_, id = servers_[i].id, s] { e->server_status(id, s); });
}

void TunnelRun::tell_list(std::size_t i, const core::proto::CatalogReply& list) {
  lists_.write(servers_[i].id, list);
  report([e = events_, id = servers_[i].id, list] { e->catalog(id, list); });
}

void TunnelRun::tell_ways(std::size_t i, const core::proto::Ways& told) {
  if (auto text = client::learned_ways(told, servers_[i].profile)) {
    report([e = events_, id = servers_[i].id, text = std::move(*text)] { e->ways(id, text); });
  }
}

void TunnelRun::tell_log(const std::string& start, log::Level level, log::Event e,
                         std::span<const log::LogField> fields) {
  report([events = events_, level, line = start + app::tunnel_log_line(e, fields)] { events->log(level, line); });
}

std::optional<std::size_t> TunnelRun::number(const std::string& server) const {
  for (std::size_t i = 0; i < servers_.size(); ++i) {
    if (servers_[i].id == server) {
      return i;
    }
  }
  return std::nullopt;
}

void TunnelRun::select(const std::string& server, std::vector<std::string> services) {
  if (const auto i = number(server)) {
    client_ ? client_->select(std::move(services)) : several_->select(*i, std::move(services));
  }
}

void TunnelRun::arrange(const std::vector<Server>& servers) {
  std::vector<std::size_t> sequence;
  std::vector<bool> takes_over(servers_.size(), true);
  for (const auto& s : servers) {
    if (const auto i = number(s.id)) {
      sequence.push_back(*i);
      takes_over[*i] = s.takes_over;
    }
  }
  if (several_) {
    several_->arrange(std::move(sequence), std::move(takes_over));
  }
}

void TunnelRun::run(const std::filesystem::path& state) {
  const auto result = client_ ? client_->run() : several_->run();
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
