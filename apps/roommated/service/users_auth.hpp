#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "config/config.hpp"
#include "server/platform.hpp"

namespace roommated {

class UsersAuth final : public roommate::server::AuthProvider {
public:
  void replace(const std::vector<User>& users) {
    auto next = std::make_shared<Map>();
    auto active = std::make_shared<std::set<std::string, std::less<>>>();
    for (const auto& u : users) {
      for (const auto& t : u.tokens) {
        (*next)[t] = roommate::server::UserRecord{u.id, u.secret, u.enabled};
      }
      if (u.enabled) {
        active->insert(u.id);
      }
    }
    std::lock_guard lock(mutex_);
    snapshot_ = std::move(next);
    active_ = std::move(active);
  }

  bool active(std::string_view user_id) override {
    std::shared_ptr<const std::set<std::string, std::less<>>> snap;
    {
      std::lock_guard lock(mutex_);
      snap = active_;
    }
    return snap && snap->contains(user_id);
  }

  std::optional<roommate::server::UserRecord> lookup(std::string_view token) override {
    std::shared_ptr<const Map> snap;
    {
      std::lock_guard lock(mutex_);
      snap = snapshot_;
    }
    if (!snap) {
      return std::nullopt;
    }
    auto it = snap->find(std::string(token));
    if (it == snap->end()) {
      return std::nullopt;
    }
    return it->second;
  }

private:
  using Map = std::map<std::string, roommate::server::UserRecord>;
  std::mutex mutex_;
  std::shared_ptr<const Map> snapshot_;
  std::shared_ptr<const std::set<std::string, std::less<>>> active_;
};

}
