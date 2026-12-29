#include "client/servers/stand_ins.hpp"

#include <algorithm>

#include "core/base/crypto.hpp"

namespace roommate::client {

StandIns::StandIns(core::Ipv4Prefix range, std::size_t capacity)
    : range_(range), capacity_(std::clamp<std::size_t>(capacity, 1, static_cast<std::size_t>(range.size() - 2))) {
  // Not from the first address: after a restart an app may still use one from before, and that one must not lead to
  // another site now.
  next_ = static_cast<std::uint32_t>(core::crypto::random_u64() % (range.size() - 2));
}

void StandIns::touch(Entry& e, Time now) {
  e.used = now;
  recent_.splice(recent_.begin(), recent_, e.pos);
}

void StandIns::drop(std::uint32_t here) {
  const auto it = by_here_.find(here);
  by_there_.erase(it->second.there);
  recent_.erase(it->second.pos);
  by_here_.erase(it);
}

core::Ipv4 StandIns::give(const There& there, Time now) {
  if (const auto it = by_there_.find(there); it != by_there_.end()) {
    touch(by_here_.at(it->second), now);
    return core::Ipv4{it->second};
  }
  if (by_here_.size() >= capacity_) {
    drop(recent_.back());
  }
  std::uint32_t here = 0;
  do {
    here = range_.network().value + 1 + next_;
    next_ = static_cast<std::uint32_t>((next_ + 1) % (range_.size() - 2));
  } while (by_here_.contains(here));
  recent_.push_front(here);
  by_here_.emplace(here, Entry{there, now, recent_.begin()});
  by_there_.emplace(there, here);
  return core::Ipv4{here};
}

std::optional<StandIns::There> StandIns::find(core::Ipv4 here, Time now) {
  const auto it = by_here_.find(here.value);
  if (it == by_here_.end()) {
    return std::nullopt;
  }
  touch(it->second, now);
  return it->second.there;
}

std::optional<core::Ipv4> StandIns::find(const There& there, Time now) {
  const auto it = by_there_.find(there);
  if (it == by_there_.end()) {
    return std::nullopt;
  }
  touch(by_here_.at(it->second), now);
  return core::Ipv4{it->second};
}

void StandIns::expire(Time idle_before) {
  while (!recent_.empty() && by_here_.at(recent_.back()).used < idle_before) {
    drop(recent_.back());
  }
}

}
