#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "manager/messages.hpp"

namespace roommate::manager {

// The operator's servers, kept in a file, and what the app shows about each. May be used from any thread.
class ServerList {
public:
  explicit ServerList(std::filesystem::path file);

  std::optional<ServerRecord> find(const std::string& id) const;
  std::vector<ServerRecord> all() const;
  // The whole list as the app gets it.
  std::string json() const;
  // The address that goes into users' links; empty lets the server choose.
  std::string link_address(const std::string& id) const;

  // Returns the view as the app gets it.
  ServerView add(const ServerRecord& r, ServerView v);
  void update(const ServerRecord& r);
  void remove(const std::string& id);
  void move(const std::string& id, int to);
  // Changes what is shown, not what is kept.
  void change_view(const ServerRecord& r, const std::function<void(ServerView&)>& change);

private:
  std::vector<ServerRecord>::iterator position(const std::string& id);
  void save() const;

  std::filesystem::path file_;
  // The private functions expect it to be held.
  mutable std::mutex mutex_;
  std::vector<ServerRecord> records_;
  std::map<std::string, ServerView> views_;
};

}
