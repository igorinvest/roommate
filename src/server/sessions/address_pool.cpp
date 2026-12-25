#include "server/sessions/address_pool.hpp"

namespace roommate::server {

AddressPool::AddressPool(core::Ipv4Prefix pool) : pool_(pool), used_(static_cast<std::size_t>(pool.size()), false) {
  used_[0] = true;
  used_[1] = true;
  used_.back() = true;
}

std::optional<core::Ipv4> AddressPool::take() {
  for (std::size_t n = 0; n < used_.size(); ++n) {
    const std::size_t i = (next_ + n) % used_.size();
    if (!used_[i]) {
      used_[i] = true;
      next_ = i + 1;
      return core::Ipv4{pool_.network().value + static_cast<std::uint32_t>(i)};
    }
  }
  return std::nullopt;
}

void AddressPool::give(core::Ipv4 ip) {
  if (pool_.contains(ip)) {
    const auto i = static_cast<std::size_t>(ip.value - pool_.network().value);
    if (i > 1 && i + 1 < used_.size()) {
      used_[i] = false;
    }
  }
}

}
