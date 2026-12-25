#include "manager/manager_core.hpp"

#include "manager/server_view.hpp"

namespace roommate::manager {

ManagerCore::ManagerCore(std::filesystem::path data_dir, std::string device_name, Host host)
    : host_(std::move(host)),
      device_name_(std::move(device_name)),
      answers_(host_.event),
      servers_(std::move(data_dir) / "servers.json"),
      connections_(host_) {}

void ManagerCore::show_change(const ServerRecord& r, const std::function<void(ServerView&)>& change) {
  servers_.change_view(r, change);
  announce();
}

void ManagerCore::refresh(const ServerRecord& r) {
  if (r.access == Access::needs_sudo) {
    announce();
    return;
  }
  show_change(r, [](ServerView& v) {
    if (v.state == ServerState::unreachable) {
      v.state = ServerState::checking;
    }
  });
  const auto status = with<admin::StatusDoc>(r, [](Roommated& rm) { return rm.status(); });
  show_change(r, [&](ServerView& v) { show(v, status); });
}

void ManagerCore::connection_failed(const ServerRecord& r, const ManagerError& e) {
  connections_.drop(r.id);
  show_change(r, [&](ServerView& v) { show_error(v, e); });
}

}
