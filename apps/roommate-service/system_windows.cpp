#include "system.hpp"

#include <cstdio>

#include "platform/windows/adapter.hpp"
#include "platform/windows/client_net.hpp"

// After our own headers: these make `interface` a word of the language.
#include <winsock2.h>

#include <windows.h>

#include <realtimeapiset.h>

namespace roommate::service {

// Windows runs one service of a name at a time, and there is no other client.
NetworkLock::NetworkLock(const std::filesystem::path&) : held_(true) {}

NetworkLock::~NetworkLock() = default;

NetworkParts network_parts(const std::filesystem::path&, std::size_t servers) {
  NetworkParts out;
  out.platform.flow = std::make_shared<platform::win::TunnelAdapter>();
  out.platform.network = std::make_shared<platform::win::ClientNetwork>();
  out.platform.watch = std::make_shared<platform::win::ClientNetWatch>();
  for (std::size_t i = 0; i < servers; ++i) {
    out.protect.push_back(std::make_shared<platform::win::ClientProtect>());
  }
  return out;
}

void undo_network_changes(const std::filesystem::path&) { platform::win::clean_up_after_crash(); }

// Only one of the two clocks counts the time asleep. They count in steps of 100 ns.
std::chrono::nanoseconds time_asleep() {
  ULONGLONG with = 0;
  ULONGLONG without = 0;
  ::QueryInterruptTime(&with);
  ::QueryUnbiasedInterruptTime(&without);
  return std::chrono::nanoseconds{static_cast<std::int64_t>(with - without) * 100};
}

std::string time_of_day() {
  SYSTEMTIME now{};
  ::GetLocalTime(&now);
  char text[16];
  std::snprintf(text, sizeof(text), "%02u:%02u:%02u", unsigned{now.wHour}, unsigned{now.wMinute},
                unsigned{now.wSecond});
  return text;
}

}
