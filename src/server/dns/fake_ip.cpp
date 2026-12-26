#include "server/dns/fake_ip.hpp"

#include "core/base/crypto.hpp"

namespace roommate::server {

FakePool::FakePool(core::Ipv4Prefix range, std::optional<core::Ipv6Prefix> range6) : range_(range), range6_(range6) {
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

core::Ip FakePool::fake(std::uint32_t number, const core::Ip& real) const noexcept {
  if (real.is_v4()) {
    return core::Ipv4{range_.network().value + number};
  }
  return core::Ipv6{range6_->network().value + number};
}

std::optional<std::uint32_t> FakePool::number(const core::Ip& fake) const noexcept {
  if (fake.is_v4()) {
    return range_.contains(fake.v4()) ? std::optional(fake.v4().value - range_.network().value) : std::nullopt;
  }
  if (!range6_ || !range6_->contains(fake.v6())) {
    return std::nullopt;
  }
  const auto n = fake.value - range6_->network().value;
  return n <= capacity_ ? std::optional(static_cast<std::uint32_t>(n)) : std::nullopt;
}

void FakePool::drop(std::uint32_t number) {
  auto it = by_number_.find(number);
  if (it == by_number_.end()) {
    return;
  }
  by_real_.erase(it->second.real);
  lru_.erase(it->second.pos);
  by_number_.erase(it);
}

std::optional<core::Ip> FakePool::map(const core::Ip& real, std::string_view service, Time now) {
  if (capacity_ == 0 || (real.is_v6() && !range6_)) {
    return std::nullopt;
  }
  if (auto it = by_real_.find(real); it != by_real_.end()) {
    auto& e = by_number_.at(it->second);
    e.service.assign(service);
    touch(e, now);
    return fake(it->second, real);
  }
  if (by_number_.size() >= capacity_) {
    drop(lru_.back());
  }
  std::uint32_t number = 0;
  do {
    number = 1 + static_cast<std::uint32_t>(next_);
    next_ = (next_ + 1) % capacity_;
  } while (by_number_.contains(number));
  lru_.push_front(number);
  by_number_.emplace(number, Entry{real, std::string(service), now, lru_.begin()});
  by_real_.emplace(real, number);
  return fake(number, real);
}

std::optional<FakePool::Hit> FakePool::real_for(const core::Ip& fake, Time now) {
  const auto n = number(fake);
  const auto it = n ? by_number_.find(*n) : by_number_.end();
  if (it == by_number_.end() || it->second.real.version != fake.version) {
    return std::nullopt;
  }
  touch(it->second, now);
  return Hit{it->second.real, &it->second.service};
}

std::optional<core::Ip> FakePool::fake_for(const core::Ip& real, Time now) {
  auto it = by_real_.find(real);
  if (it == by_real_.end()) {
    return std::nullopt;
  }
  touch(by_number_.at(it->second), now);
  return fake(it->second, real);
}

std::size_t FakePool::expire(Time idle_before) {
  std::size_t n = 0;
  while (!lru_.empty() && by_number_.at(lru_.back()).used < idle_before) {
    drop(lru_.back());
    ++n;
  }
  return n;
}

}
