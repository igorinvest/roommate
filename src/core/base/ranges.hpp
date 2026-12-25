#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::core {

class RangeSet {
public:
  struct Range {
    std::uint32_t first;
    std::uint32_t last;
    friend bool operator==(const Range&, const Range&) = default;
  };

  void add(std::uint32_t first, std::uint32_t last);
  void add(Ipv4Prefix p) { add(p.network().value, p.last().value); }
  void add(const RangeSet& other);
  void subtract(std::uint32_t first, std::uint32_t last);
  void subtract(Ipv4Prefix p) { subtract(p.network().value, p.last().value); }
  void subtract(const RangeSet& other);

  bool contains(Ipv4 a) const noexcept;
  bool overlaps(std::uint32_t first, std::uint32_t last) const noexcept;
  bool empty() const noexcept { return ranges_.empty(); }
  std::uint64_t size() const noexcept;
  const std::vector<Range>& ranges() const noexcept { return ranges_; }

  std::vector<Ipv4Prefix> to_prefixes() const;

  friend bool operator==(const RangeSet&, const RangeSet&) = default;

private:
  std::vector<Range> ranges_;
};

}
