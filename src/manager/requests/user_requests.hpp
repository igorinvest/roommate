#pragma once

#include "manager/manager_core.hpp"

namespace roommate::manager {

// Requests about a server's users, this device among them.
class UserRequests {
public:
  explicit UserRequests(ManagerCore& core) : core_(core) {}

  // On the server's thread; false when the request is not one of these.
  bool handle(const AppRequest& q, const ServerRecord& r);

  // The same user on each of the chosen servers; one answer when all are done.
  void add_to_several(const AppRequest& q);

private:
  void change(const AppRequest& q, const ServerRecord& r);
  void link(const AppRequest& q, const ServerRecord& r);
  void connect_device(const AppRequest& q, const ServerRecord& r);
  AddResult add(const std::string& server, const std::string& name);

  ManagerCore& core_;
};

}
