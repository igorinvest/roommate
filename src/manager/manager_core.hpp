#pragma once

#include <functional>
#include <string>

#include "manager/answers.hpp"
#include "manager/connections.hpp"
#include "manager/manager.hpp"
#include "manager/roommated.hpp"
#include "manager/server_list.hpp"
#include "manager/workers.hpp"

namespace roommate::manager {

// What all requests share: the list of servers, the connections to them, the threads, and the way to answer.
class ManagerCore {
public:
  ManagerCore(std::filesystem::path data_dir, std::string device_name, Host host);

  const Host& host() const noexcept { return host_; }
  const std::string& device_name() const noexcept { return device_name_; }
  const Answers& answers() const noexcept { return answers_; }
  ServerList& servers() noexcept { return servers_; }
  Connections& connections() noexcept { return connections_; }
  Workers& workers() noexcept { return workers_; }

  // Tells the app the list as it is now.
  void announce() { answers_.news(servers_.json()); }
  // Changes what the app shows about the server, and tells it.
  void show_change(const ServerRecord& r, const std::function<void(ServerView&)>& change);
  // Asks the server for its state. On the server's thread, like with().
  void refresh(const ServerRecord& r);

  // Runs `body` with the server's roommated. A failed connection marks the server unreachable.
  template <typename T>
  Got<T> with(const ServerRecord& r, const std::function<Got<T>(Roommated&)>& body) {
    auto runner = connections_.get_for_request(r);
    if (!runner) {
      connection_failed(r, runner.error());
      return std::unexpected(runner.error());
    }
    Roommated roommated(**runner, r.access == Access::sudo);
    auto out = body(roommated);
    if (!out && out.error().kind == Fail::connection) {
      connection_failed(r, out.error());
    }
    return out;
  }

private:
  void connection_failed(const ServerRecord& r, const ManagerError& e);

  Host host_;
  std::string device_name_;
  Answers answers_;
  ServerList servers_;
  Connections connections_;
  // Declared last: destroyed first, so running jobs end before what they use.
  Workers workers_;
};

}
