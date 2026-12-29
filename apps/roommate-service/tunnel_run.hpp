#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "client/client.hpp"
#include "client/profile/profile.hpp"
#include "core/base/lifetime.hpp"
#include "core/io/loop.hpp"
#include "system.hpp"

namespace roommate::service {

// One run of the client on a thread of its own, from start to end. What it reports comes on the service's loop, and
// not after the object is gone.
class TunnelRun {
public:
  enum class Kind {
    tunnel,  // the VPN
    ask,     // only signs in and reads what the server offers; this computer's network stays as it is
  };
  struct Events {
    std::function<void(const client::StatusInfo&)> status;
    std::function<void(const core::proto::CatalogReply&)> catalog;
    std::function<void(const std::string&)> ways;
    std::function<void(log::Level, const std::string&)> log;
    // The last one. The object may be destroyed in it.
    std::function<void(core::Errc)> ended;
  };

  // `state`: where the changes to this computer's network are written down, to undo them after a crash.
  static std::expected<std::unique_ptr<TunnelRun>, std::string> start(core::Loop& loop, const client::Profile& profile,
                                                                      Kind kind, const std::filesystem::path& state,
                                                                      Events events);
  // Undoes what a run that was killed left behind.
  static void clean_up_after_crash(const std::filesystem::path& state);

  // Waits until the client has given back the network.
  ~TunnelRun();
  TunnelRun(const TunnelRun&) = delete;
  TunnelRun& operator=(const TunnelRun&) = delete;

  void stop() { client_->stop(); }
  void woke() { client_->woke(); }
  void select(std::vector<std::string> services) { client_->select(std::move(services)); }

private:
  TunnelRun(core::Loop& loop, Events events);
  client::ClientCallbacks callbacks(const client::Profile& profile);
  void run(const std::filesystem::path& state);
  // Calls it on the service's loop, unless this object is gone by then.
  void report(std::function<void()> call);

  core::Loop& loop_;
  std::shared_ptr<const Events> events_;
  core::Lifetime lifetime_;
  core::Lifetime::Watch alive_;
  std::unique_ptr<NetworkLock> lock_;
  std::unique_ptr<client::Client> client_;
  std::thread thread_;
};

}
