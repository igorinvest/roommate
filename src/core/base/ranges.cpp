#include "core/base/ranges.hpp"

#include <algorithm>

namespace roommate::core {

void RangeSet::add(std::uint32_t first, std::uint32_t last) {
  if (first > last) {
    return;
  }
  std::vector<Range> out;
  out.reserve(ranges_.size() + 1);
  std::uint64_t lo = first;
  std::uint64_t hi = last;
  bool placed = false;
  for (const auto& r : ranges_) {
    if (std::uint64_t{r.last} + 1 < lo) {
      out.push_back(r);
    } else if (r.first > hi + 1) {
      if (!placed) {
        out.push_back({static_cast<std::uint32_t>(lo), static_cast<std::uint32_t>(hi)});
        placed = true;
      }
      out.push_back(r);
    } else {
      lo = std::min<std::uint64_t>(lo, r.first);
      hi = std::max<std::uint64_t>(hi, r.last);
    }
  }
  if (!placed) {
    out.push_back({static_cast<std::uint32_t>(lo), static_cast<std::uint32_t>(hi)});
  }
  ranges_ = std::move(out);
}

void RangeSet::add(const RangeSet& other) {
  for (const auto& r : other.ranges_) {
    add(r.first, r.last);
  }
}

void RangeSet::subtract(std::uint32_t first, std::uint32_t last) {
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
      out.push_back({r.first, first - 1});
    }
    if (r.last > last) {
      out.push_back({last + 1, r.last});
    }
  }
  ranges_ = std::move(out);
}

void RangeSet::subtract(const RangeSet& other) {
  for (const auto& r : other.ranges_) {
    subtract(r.first, r.last);
  }
}

bool RangeSet::contains(Ipv4 a) const noexcept {
  auto it = std::upper_bound(ranges_.begin(), ranges_.end(), a.value,
                             [](std::uint32_t v, const Range& r) { return v < r.first; });
  if (it == ranges_.begin()) {
    return false;
  }
  --it;
  return a.value <= it->last;
}

bool RangeSet::overlaps(std::uint32_t first, std::uint32_t last) const noexcept {
  for (const auto& r : ranges_) {
    if (r.first <= last && first <= r.last) {
      return true;
    }
  }
  return false;
}

std::uint64_t RangeSet::size() const noexcept {
  std::uint64_t n = 0;
  for (const auto& r : ranges_) {
    n += std::uint64_t{r.last} - r.first + 1;
  }
  return n;
}

std::vector<Ipv4Prefix> RangeSet::to_prefixes() const {
  std::vector<Ipv4Prefix> out;
  for (const auto& r : ranges_) {
    std::uint64_t lo = r.first;
    const std::uint64_t hi = r.last;
    while (lo <= hi) {
      std::uint8_t len = 32;
      while (len > 0) {
        const std::uint64_t sz = std::uint64_t{1} << (32 - (len - 1));
        if ((lo & (sz - 1)) != 0 || lo + sz - 1 > hi) {
          break;
        }
        --len;
      }
      out.push_back(Ipv4Prefix{Ipv4{static_cast<std::uint32_t>(lo)}, len});
      lo += std::uint64_t{1} << (32 - len);
    }
  }
  return out;
}

}
