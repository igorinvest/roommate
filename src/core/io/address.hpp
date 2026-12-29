#pragma once

#include "core/base/net.hpp"
#include "core/io/socket.hpp"

namespace roommate::core {

struct Address {
  sockaddr_storage storage{};
  socklen_t len = 0;

  static Address from(const sockaddr* sa, socklen_t len) noexcept;
  static Address from(const Endpoint& at) noexcept { return from(Destination(at)); }
  static Address from(const Destination& at) noexcept;
  const sockaddr* get() const noexcept { return reinterpret_cast<const sockaddr*>(&storage); }
  sockaddr* get() noexcept { return reinterpret_cast<sockaddr*>(&storage); }
  friend bool operator==(const Address& a, const Address& b) noexcept;
};

// Whether this machine can reach the IPv6 internet: it has a route there and a public address to send from.
// Asks the system only; nothing is sent.
bool has_ipv6() noexcept;

}
