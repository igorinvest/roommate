#pragma once

#include "manager/manager_core.hpp"

namespace roommate::manager {

// Requests about a server itself.
class ServerRequests {
public:
  explicit ServerRequests(ManagerCore& core) : core_(core) {}

  // On the server's thread; false when the request is not one of these.
  bool handle(const AppRequest& q, const ServerRecord& r);

  // At once, on the caller's thread.
  void refresh(const AppRequest& q);
  bool handle_now(const AppRequest& q, const ServerRecord& r);

private:
  void update(const AppRequest& q, const ServerRecord& r);
  void remove(const AppRequest& q, const ServerRecord& r);
  void move(const AppRequest& q, const ServerRecord& r);

  void selftest(const AppRequest& q, const ServerRecord& r);
  void recheck_sudo(const AppRequest& q, const ServerRecord& r);
  void restart(const AppRequest& q, const ServerRecord& r);

  ManagerCore& core_;
};

}
