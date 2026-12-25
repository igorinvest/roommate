#include "core/io/address.hpp"

#include <cstring>

#include <netinet/in.h>

namespace roommate::core {

Address Address::from(const sockaddr* sa, socklen_t len) noexcept {
  Address a;
  if (sa != nullptr && len <= sizeof(a.storage)) {
    std::memcpy(&a.storage, sa, len);
    a.len = len;
  }
  return a;
}

Address Address::from(const Endpoint& at) noexcept {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(at.port);
  sa.sin_addr.s_addr = htonl(at.addr.value);
  return from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
}

bool operator==(const Address& a, const Address& b) noexcept {
  return a.len == b.len && std::memcmp(&a.storage, &b.storage, a.len) == 0;
}

}
