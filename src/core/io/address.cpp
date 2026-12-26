#include "core/io/address.hpp"

#include <cstring>

#include <netinet/in.h>
#include <unistd.h>

namespace roommate::core {

Address Address::from(const sockaddr* sa, socklen_t len) noexcept {
  Address a;
  if (sa != nullptr && len <= sizeof(a.storage)) {
    std::memcpy(&a.storage, sa, len);
    a.len = len;
  }
  return a;
}

Address Address::from(const Destination& at) noexcept {
  if (at.addr.is_v6()) {
    sockaddr_in6 sa{};
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(at.port);
    const auto b = at.addr.v6().bytes();
    std::memcpy(&sa.sin6_addr, b.data(), b.size());
    return from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
  }
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(at.port);
  sa.sin_addr.s_addr = htonl(at.addr.v4().value);
  return from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
}

bool has_ipv6() noexcept {
  const int fd = ::socket(AF_INET6, SOCK_DGRAM, 0);
  if (fd < 0) {
    return false;
  }
  // Any public address will do: connecting a UDP socket only looks up the route.
  const auto to = Address::from(Destination{Ipv6{uint128{0x2600} << 112 | 1}, 53});
  sockaddr_in6 own{};
  socklen_t len = sizeof(own);
  const bool ok = ::connect(fd, to.get(), to.len) == 0 && ::getsockname(fd, reinterpret_cast<sockaddr*>(&own), &len) == 0;
  ::close(fd);
  return ok && (own.sin6_addr.s6_addr[0] & 0xe0) == 0x20;  // 2000::/3
}

bool operator==(const Address& a, const Address& b) noexcept {
  return a.len == b.len && std::memcmp(&a.storage, &b.storage, a.len) == 0;
}

}
