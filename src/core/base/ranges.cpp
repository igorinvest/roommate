#include "core/base/ranges.hpp"

#include <algorithm>

namespace roommate::core {

// The last address has no next one, so nothing here adds 1 to an address before comparing.

template <typename A, typename P>
void BasicRangeSet<A, P>::add(Value first, Value last) {
  if (first > last) {
    return;
  }
  std::vector<Range> out;
  out.reserve(ranges_.size() + 1);
  Range now{first, last};
  bool placed = false;
  for (const auto& r : ranges_) {
    if (r.last < now.first && now.first - r.last > 1) {
      out.push_back(r);
    } else if (r.first > now.last && r.first - now.last > 1) {
      if (!placed) {
        out.push_back(now);
        placed = true;
      }
      out.push_back(r);
    } else {
      now.first = std::min(now.first, r.first);
      now.last = std::max(now.last, r.last);
    }
  }
  if (!placed) {
    out.push_back(now);
  }
  ranges_ = std::move(out);
}

template <typename A, typename P>
void BasicRangeSet<A, P>::add(const BasicRangeSet& other) {
  for (const auto& r : other.ranges_) {
    add(r.first, r.last);
  }
}

template <typename A, typename P>
void BasicRangeSet<A, P>::subtract(Value first, Value last) {
  if (first > last) {
    return;
  }
  std::vector<Range> out;
  out.reserve(ranges_.size() + 1);
  for (const auto& r : ranges_) {
    if (r.last < first || r.first > last) {
      out.push_back(r);
      continue;
    }
    if (r.first < first) {
      out.push_back({r.first, static_cast<Value>(first - 1)});
    }
    if (r.last > last) {
      out.push_back({static_cast<Value>(last + 1), r.last});
    }
  }
  ranges_ = std::move(out);
}

template <typename A, typename P>
void BasicRangeSet<A, P>::subtract(const BasicRangeSet& other) {
  for (const auto& r : other.ranges_) {
    subtract(r.first, r.last);
  }
}

template <typename A, typename P>
bool BasicRangeSet<A, P>::contains(A a) const noexcept {
  auto it = std::upper_bound(ranges_.begin(), ranges_.end(), a.value,
                             [](Value v, const Range& r) { return v < r.first; });
  if (it == ranges_.begin()) {
    return false;
  }
  --it;
  return a.value <= it->last;
}

template <typename A, typename P>
bool BasicRangeSet<A, P>::overlaps(Value first, Value last) const noexcept {
  return std::any_of(ranges_.begin(), ranges_.end(),
                     [&](const Range& r) { return r.first <= last && first <= r.last; });
}

template <typename A, typename P>
auto BasicRangeSet<A, P>::size() const noexcept -> Size {
  Size n = 0;
  for (const auto& r : ranges_) {
    n += Size{r.last} - r.first + 1;
  }
  return n;
}

template <typename A, typename P>
std::vector<P> BasicRangeSet<A, P>::to_prefixes() const {
  std::vector<P> out;
  for (const auto& r : ranges_) {
    for (auto first = r.first;;) {
      P p{A{first}, static_cast<std::uint8_t>(bits)};
      while (p.len > 0) {
        const P wider{A{first}, static_cast<std::uint8_t>(p.len - 1)};
        if (wider.network().value != first || wider.last().value > r.last) {
          break;
        }
        p = wider;
      }
      out.push_back(p);
      if (p.last().value == r.last) {
        break;
      }
      first = p.last().value + 1;
    }
  }
  return out;
}

template class BasicRangeSet<Ipv4, Ipv4Prefix>;
template class BasicRangeSet<Ipv6, Ipv6Prefix>;

void IpSet::add(const Prefix& p) {
  if (p.is_v4()) {
    v4.add(p.v4());
  } else {
    v6.add(p.v6());
  }
}

void IpSet::add(const IpSet& other) {
  v4.add(other.v4);
  v6.add(other.v6);
}

std::vector<Prefix> IpSet::to_prefixes() const {
  std::vector<Prefix> out;
  for (const auto& p : v4.to_prefixes()) {
    out.emplace_back(p);
  }
  for (const auto& p : v6.to_prefixes()) {
    out.emplace_back(p);
  }
  return out;
}

}
