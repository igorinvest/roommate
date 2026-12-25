#pragma once

#include <sys/socket.h>

#include "core/base/net.hpp"

namespace roommate::core {

struct Address {
  sockaddr_storage storage{};
  socklen_t len = 0;

  static Address from(const sockaddr* sa, socklen_t len) noexcept;
  static Address from(const Endpoint& at) noexcept;
  const sockaddr* get() const noexcept { return reinterpret_cast<const sockaddr*>(&storage); }
  sockaddr* get() noexcept { return reinterpret_cast<sockaddr*>(&storage); }
  friend bool operator==(const Address& a, const Address& b) noexcept;
};

}
