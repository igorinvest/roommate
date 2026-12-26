#pragma once

#include <cstdint>
#include <type_traits>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::core {

// Addresses of one kind, as ranges that neither touch nor overlap, in order.
template <typename Address, typename AddressPrefix>
class BasicRangeSet {
public:
  using Value = decltype(Address::value);
  using Size = std::conditional_t<sizeof(Value) == 4, std::uint64_t, uint128>;
  static constexpr unsigned bits = sizeof(Value) * 8;

  struct Range {
    Value first;
    Value last;
    friend bool operator==(const Range&, const Range&) = default;
  };

  void add(Value first, Value last);
  void add(AddressPrefix p) { add(p.network().value, p.last().value); }
  void add(const BasicRangeSet& other);
  void subtract(Value first, Value last);
  void subtract(AddressPrefix p) { subtract(p.network().value, p.last().value); }
  void subtract(const BasicRangeSet& other);

  bool contains(Address a) const noexcept;
  bool overlaps(Value first, Value last) const noexcept;
  bool empty() const noexcept { return ranges_.empty(); }
  // Of the whole IPv6 space it is one more than fits, and so 0.
  Size size() const noexcept;
  const std::vector<Range>& ranges() const noexcept { return ranges_; }

  std::vector<AddressPrefix> to_prefixes() const;

  friend bool operator==(const BasicRangeSet&, const BasicRangeSet&) = default;

private:
  std::vector<Range> ranges_;
};

extern template class BasicRangeSet<Ipv4, Ipv4Prefix>;
extern template class BasicRangeSet<Ipv6, Ipv6Prefix>;

using RangeSet = BasicRangeSet<Ipv4, Ipv4Prefix>;
using RangeSet6 = BasicRangeSet<Ipv6, Ipv6Prefix>;

// Addresses of both kinds.
struct IpSet {
  RangeSet v4;
  RangeSet6 v6;

  void add(const Prefix& p);
  void add(const IpSet& other);
  bool contains(const Ip& a) const noexcept { return a.is_v4() ? v4.contains(a.v4()) : v6.contains(a.v6()); }
  bool empty() const noexcept { return v4.empty() && v6.empty(); }
  // IPv4 first.
  std::vector<Prefix> to_prefixes() const;
  friend bool operator==(const IpSet&, const IpSet&) = default;
};

}
