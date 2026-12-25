#include "server/dns/fake_ip.hpp"

#include "core/base/crypto.hpp"

namespace roommate::server {

FakePool::FakePool(core::Ipv4Prefix range) : range_(range) {
  const auto size = range.size();
  capacity_ = size > 2 ? static_cast<std::size_t>(size - 2) : 0;
  // Not from the first address: after a restart an app may still use one it got before, and that one must
  // not lead to another site now.
  next_ = capacity_ > 0 ? static_cast<std::size_t>(core::crypto::random_u64() % capacity_) : 0;
}

void FakePool::touch(Entry& e, Time now) {
  e.used = now;
  lru_.splice(lru_.begin(), lru_, e.pos);
}

void FakePool::drop(std::uint32_t fake) {
  auto it = by_fake_.find(fake);
  if (it == by_fake_.end()) {
    return;
  }
  by_real_.erase(it->second.real.value);
  lru_.erase(it->second.pos);
  by_fake_.erase(it);
}

std::optional<core::Ipv4> FakePool::map(core::Ipv4 real, std::string_view service, Time now) {
  if (capacity_ == 0) {
    return std::nullopt;
  }
  if (auto it = by_real_.find(real.value); it != by_real_.end()) {
    auto& e = by_fake_.at(it->second);
    e.service.assign(service);
    touch(e, now);
    return core::Ipv4{it->second};
  }
  if (by_fake_.size() >= capacity_) {
    drop(lru_.back());
  }
  std::uint32_t fake = 0;
  for (;;) {
    fake = range_.network().value + 1 + static_cast<std::uint32_t>(next_);
    next_ = (next_ + 1) % capacity_;
    if (!by_fake_.contains(fake)) {
      break;
    }
  }
  lru_.push_front(fake);
  by_fake_.emplace(fake, Entry{real, std::string(service), now, lru_.begin()});
  by_real_.emplace(real.value, fake);
  return core::Ipv4{fake};
}

std::optional<FakePool::Hit> FakePool::real_for(core::Ipv4 fake, Time now) {
  auto it = by_fake_.find(fake.value);
  if (it == by_fake_.end()) {
    return std::nullopt;
  }
  touch(it->second, now);
  return Hit{it->second.real, &it->second.service};
}

std::optional<core::Ipv4> FakePool::fake_for(core::Ipv4 real, Time now) {
  auto it = by_real_.find(real.value);
  if (it == by_real_.end()) {
    return std::nullopt;
  }
  touch(by_fake_.at(it->second), now);
  return core::Ipv4{it->second};
}

std::size_t FakePool::expire(Time idle_before) {
  std::size_t n = 0;
  while (!lru_.empty() && by_fake_.at(lru_.back()).used < idle_before) {
    drop(lru_.back());
    ++n;
  }
  return n;
}

}
