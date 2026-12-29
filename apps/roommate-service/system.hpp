#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "client/platform.hpp"

// What the service needs from the system it runs on. system_linux.cpp and system_windows.cpp have the two versions.

namespace roommate::service {

// Only one client at a time may change this computer's network. Held while the object exists.
class NetworkLock {
public:
  // `state`: where the changes are written down.
  explicit NetworkLock(const std::filesystem::path& state);
  ~NetworkLock();
  NetworkLock(const NetworkLock&) = delete;
  NetworkLock& operator=(const NetworkLock&) = delete;

  bool held() const { return held_; }

private:
  [[maybe_unused]] int fd_ = -1;
  bool held_ = false;
};

// What a client uses to change the network. `protect`: one for each server it uses, and none for a client that only
// asks a server and changes nothing. That in `platform` is not set.
struct NetworkParts {
  client::Platform platform;
  std::vector<std::shared_ptr<client::SocketProtect>> protect;
};
NetworkParts network_parts(const std::filesystem::path& state, std::size_t servers);

// Undoes the changes a client left behind. Only with the lock.
void undo_network_changes(const std::filesystem::path& state);

// How long this computer has slept since it started.
std::chrono::nanoseconds time_asleep();

// Hours, minutes and seconds.
std::string time_of_day();

}
