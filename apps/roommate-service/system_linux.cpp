#include "system.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <ctime>

#include "platform/linux/client_net.hpp"

namespace roommate::service {

namespace {

constexpr const char* interface_name = "roommate0";

}

NetworkLock::NetworkLock(const std::filesystem::path& state) {
  std::error_code ec;
  std::filesystem::create_directories(state.parent_path(), ec);
  fd_ = ::open((state.string() + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  held_ = fd_ >= 0 && ::flock(fd_, LOCK_EX | LOCK_NB) == 0;
}

NetworkLock::~NetworkLock() {
  if (fd_ >= 0) {
    ::close(fd_);
  }
}

NetworkParts network_parts(const std::filesystem::path& state, std::size_t servers) {
  const auto changes = std::make_shared<platform::StateFile>(state);
  NetworkParts out;
  out.platform.packets = std::make_shared<platform::lnx::ClientPacketIO>(interface_name);
  out.platform.network = std::make_shared<platform::lnx::ClientNetwork>(changes);
  out.platform.watch = std::make_shared<platform::lnx::ClientNetWatch>();
  for (std::size_t i = 0; i < servers; ++i) {
    out.protect.push_back(std::make_shared<platform::lnx::ClientProtect>(changes));
  }
  return out;
}

void undo_network_changes(const std::filesystem::path& state) {
  if (std::filesystem::exists(state)) {
    (void)platform::lnx::cleanup_from_state(state);
  }
}

// Only one of the two clocks counts the time asleep.
std::chrono::nanoseconds time_asleep() {
  timespec with{};
  timespec without{};
  ::clock_gettime(CLOCK_BOOTTIME, &with);
  ::clock_gettime(CLOCK_MONOTONIC, &without);
  return std::chrono::seconds{with.tv_sec - without.tv_sec} + std::chrono::nanoseconds{with.tv_nsec - without.tv_nsec};
}

std::string time_of_day() {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
  ::localtime_r(&now, &tm);
  char text[16];
  std::strftime(text, sizeof(text), "%H:%M:%S", &tm);
  return text;
}

}
