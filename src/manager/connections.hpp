#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "manager/manager.hpp"
#include "manager/messages.hpp"

namespace roommate::manager {

// The SSH connections to the servers: opens one when it is needed and keeps it for the next command. Each
// server's connection is used only on that server's thread.
class Connections {
public:
  // `host` must outlive this object.
  explicit Connections(const Host& host);

  // `key_secret` is for a key file that is not kept yet.
  Got<Credentials> credentials(const KeyRef& key, const std::string& key_secret = {}) const;
  // Opens a connection that is not kept. With an empty `pinned` any server is taken.
  std::expected<SshConnection, SshError> open(const Target& target, const Credentials& credentials,
                                              const std::string& pinned) const;

  // The kept connection, or a new one to the server with the pinned host key.
  Got<std::shared_ptr<Runner>> get(const ServerRecord& r);
  // For one request: like get(), and if the kept connection turns out to be dead before a command has
  // started, that command runs on a new one, once. A command that started is never repeated.
  Got<std::unique_ptr<Runner>> get_for_request(const ServerRecord& r);
  void keep(const std::string& id, std::shared_ptr<Runner> runner);
  void drop(const std::string& id);

private:
  class ForRequest;

  Connector connect_;
  const Host& host_;
  std::mutex mutex_;
  std::map<std::string, std::shared_ptr<Runner>> kept_;
};

}
