#pragma once

#include <sys/socket.h>

namespace roommate::core {

struct Address {
  sockaddr_storage storage{};
  socklen_t len = 0;

  static Address from(const sockaddr* sa, socklen_t len) noexcept;
  const sockaddr* get() const noexcept { return reinterpret_cast<const sockaddr*>(&storage); }
  sockaddr* get() noexcept { return reinterpret_cast<sockaddr*>(&storage); }
  friend bool operator==(const Address& a, const Address& b) noexcept;
};

}
