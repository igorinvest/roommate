#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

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

// What a client uses to change the network. With `only_ask` it changes nothing.
client::Platform tunnel_platform(const std::filesystem::path& state, bool only_ask);

// Undoes the changes a client left behind. Only with the lock.
void undo_network_changes(const std::filesystem::path& state);

// How long this computer has slept since it started.
std::chrono::nanoseconds time_asleep();

// Hours, minutes and seconds.
std::string time_of_day();

}
