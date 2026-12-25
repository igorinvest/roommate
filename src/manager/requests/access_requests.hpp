#pragma once

#include "manager/manager_core.hpp"

namespace roommate::manager {

// Requests about the devices that may manage a server: the keys the app added to the login.
class AccessRequests {
public:
  explicit AccessRequests(ManagerCore& core) : core_(core) {}

  // On the server's thread; false when the request is not one of these.
  bool handle(const AppRequest& q, const ServerRecord& r);

private:
  void list(const AppRequest& q, const ServerRecord& r);
  void remove(const AppRequest& q, const ServerRecord& r);
  // Empty when this device does not use its own key there.
  std::string own_fingerprint(const ServerRecord& r) const;

  ManagerCore& core_;
};

}
