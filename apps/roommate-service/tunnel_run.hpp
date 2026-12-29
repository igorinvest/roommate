#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "client/client.hpp"
#include "client/profile/profile.hpp"
#include "client/servers/several_servers.hpp"
#include "core/base/lifetime.hpp"
#include "core/io/loop.hpp"
#include "kept_lists.hpp"
#include "system.hpp"

namespace roommate::service {

// One run of the client on a thread of its own, from start to end. What it reports comes on the service's loop, and
// not after the object is gone.
class TunnelRun {
public:
  struct Server {
    std::string id;
    // With the user's choices in it.
    client::Profile profile;
    bool takes_over = true;
  };
  struct Events {
    // Of all servers together. With several, it does not say why one is lost.
    std::function<void(const client::StatusInfo&)> status;
    std::function<void(const std::string& server, const client::StatusInfo&)> server_status;
    std::function<void(const std::string& server, const core::proto::CatalogReply&)> catalog;
    std::function<void(const std::string& server, const std::string&)> ways;
    std::function<void(log::Level, const std::string&)> log;
    // The last one. The object may be destroyed in it.
    std::function<void(core::Errc)> ended;
  };

  // The VPN, with these servers, the first one first. `state`: where the changes to this computer's network are written
  // down, to undo them after a crash. `lists`: see app::KeptLists.
  static std::expected<std::unique_ptr<TunnelRun>, std::string> start(core::Loop& loop, std::vector<Server> servers,
                                                                      const std::filesystem::path& state,
                                                                      const std::filesystem::path& lists,
                                                                      Events events);
  // Only signs in and reads what the server offers; this computer's network stays as it is.
  static std::expected<std::unique_ptr<TunnelRun>, std::string> ask(core::Loop& loop, Server server, Events events);
  // Undoes what a run that was killed left behind.
  static void clean_up_after_crash(const std::filesystem::path& state);

  // Waits until the client has given back the network.
  ~TunnelRun();
  TunnelRun(const TunnelRun&) = delete;
  TunnelRun& operator=(const TunnelRun&) = delete;

  void stop() { client_ ? client_->stop() : several_->stop(); }
  void woke() { client_ ? client_->woke() : several_->woke(); }
  // Nothing happens when this run does not use the server.
  void select(const std::string& server, std::vector<std::string> services);
  // The same servers in another order.
  void arrange(const std::vector<Server>& servers);

private:
  TunnelRun(core::Loop& loop, std::vector<Server> servers, app::KeptLists lists, Events events);
  static std::expected<std::unique_ptr<TunnelRun>, std::string> begin(std::unique_ptr<TunnelRun> run,
                                                                      const std::filesystem::path& state);
  std::optional<core::Errc> create(const std::filesystem::path& state);
  std::optional<std::size_t> number(const std::string& server) const;
  void tell_status(std::size_t i, const client::StatusInfo& s);
  void tell_list(std::size_t i, const core::proto::CatalogReply& list);
  void tell_ways(std::size_t i, const core::proto::Ways& told);
  void tell_log(const std::string& start, log::Level level, log::Event e, std::span<const log::LogField> fields);
  void run(const std::filesystem::path& state);
  // Calls it on the service's loop, unless this object is gone by then.
  void report(std::function<void()> call);

  core::Loop& loop_;
  const std::vector<Server> servers_;
  const app::KeptLists lists_;
  std::shared_ptr<const Events> events_;
  core::Lifetime lifetime_;
  core::Lifetime::Watch alive_;
  std::unique_ptr<NetworkLock> lock_;
  // One of these.
  std::unique_ptr<client::Client> client_;
  std::unique_ptr<client::SeveralServers> several_;
  std::thread thread_;
};

}
