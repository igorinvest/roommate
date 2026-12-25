#include "core/io/address.hpp"

#include <cstring>

namespace roommate::core {

Address Address::from(const sockaddr* sa, socklen_t len) noexcept {
  Address a;
  if (sa != nullptr && len <= sizeof(a.storage)) {
    std::memcpy(&a.storage, sa, len);
    a.len = len;
  }
  return a;
}

bool operator==(const Address& a, const Address& b) noexcept {
  return a.len == b.len && std::memcmp(&a.storage, &b.storage, a.len) == 0;
}

}
