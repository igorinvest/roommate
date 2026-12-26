#pragma once

#include "manager/manager_core.hpp"

namespace roommate::manager {

// Requests about a server's settings and its catalog of services.
class SettingRequests {
public:
  explicit SettingRequests(ManagerCore& core) : core_(core) {}

  // On the server's thread; false when the request is not one of these.
  bool handle(const AppRequest& q, const ServerRecord& r);

private:
  void list(const AppRequest& q, const ServerRecord& r);
  void set(const AppRequest& q, const ServerRecord& r);
  void unset(const AppRequest& q, const ServerRecord& r);
  void import_certificate(const AppRequest& q, const ServerRecord& r);
  void catalog(const AppRequest& q, const ServerRecord& r);
  void add_service(const AppRequest& q, const ServerRecord& r);
  void remove_service(const AppRequest& q, const ServerRecord& r);
  void refresh_catalog(const AppRequest& q, const ServerRecord& r);

  using Change = std::function<Got<admin::SettingDoc>(Roommated&)>;
  void change(const AppRequest& q, const ServerRecord& r, const Change& body);

  ManagerCore& core_;
};

}
