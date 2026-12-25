#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "manager/manager_core.hpp"

namespace roommate::manager {

// Adding a server, in two steps: connect and show the server's identity; keep it once the operator trusts it.
class NewServer {
public:
  explicit NewServer(ManagerCore& core) : core_(core) {}

  void add(const AppRequest& q);
  void trust(const AppRequest& q);
  void cancel(const AppRequest& q);

private:
  // A server that waits for the operator's answer.
  struct Waiting {
    Target target;
    std::string name;
    KeyRef key;
    std::string key_secret;
    std::shared_ptr<Runner> runner;
    std::string fingerprint;
  };

  void connect(const AppRequest& q, const std::string& id);
  void accept(const AppRequest& q, const Waiting& w);
  std::optional<Waiting> take(const std::string& id);

  ManagerCore& core_;
  std::mutex mutex_;
  std::map<std::string, Waiting> waiting_;
};

}
