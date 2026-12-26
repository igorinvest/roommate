#include <gtest/gtest.h>

#include "core/base/ranges.hpp"
#include "core/wire/capsule.hpp"

using namespace roommate::core;

namespace {

Ipv4Prefix P(const char* s) { return *Ipv4Prefix::parse(s); }

}

TEST(RangeSet, AddMergesAdjacentAndOverlapping) {
  RangeSet s;
  s.add(P("10.0.0.0/24"));
  s.add(P("10.0.1.0/24"));
  s.add(P("10.0.3.0/24"));
  s.add(P("10.0.0.128/25"));
  ASSERT_EQ(s.ranges().size(), 2u);
  EXPECT_EQ(s.to_prefixes(), (std::vector<Ipv4Prefix>{P("10.0.0.0/23"), P("10.0.3.0/24")}));
  s.add(P("10.0.2.0/24"));
  EXPECT_EQ(s.to_prefixes(), (std::vector<Ipv4Prefix>{P("10.0.0.0/22")}));
}

TEST(RangeSet, SubtractSplits) {
  RangeSet s;
  s.add(P("10.0.0.0/22"));
  s.subtract(P("10.0.1.0/24"));
  EXPECT_EQ(s.to_prefixes(), (std::vector<Ipv4Prefix>{P("10.0.0.0/24"), P("10.0.2.0/23")}));
  EXPECT_TRUE(s.contains(*Ipv4::parse("10.0.0.5")));
  EXPECT_FALSE(s.contains(*Ipv4::parse("10.0.1.5")));
  EXPECT_TRUE(s.contains(*Ipv4::parse("10.0.3.255")));
  EXPECT_FALSE(s.contains(*Ipv4::parse("10.0.4.0")));
}

TEST(RangeSet, ComplementPlusSetCoversEverythingExactly) {
  RangeSet country;
  country.add(P("192.0.2.0/24"));
  country.add(P("5.0.0.0/8"));
  country.add(P("0.0.0.0/8"));
  RangeSet all;
  all.add(0, 0xffffffffu);
  RangeSet rest = all;
  rest.subtract(country);
  EXPECT_EQ(rest.size() + country.size(), std::uint64_t{1} << 32);
  RangeSet back = rest;
  back.add(country);
  EXPECT_EQ(back, all);
  EXPECT_FALSE(rest.overlaps(0xc0000200u, 0xc00002ffu));
}

TEST(RangeSet, EdgesOfAddressSpace) {
  RangeSet s;
  s.add(0, 0xffffffffu);
  EXPECT_EQ(s.size(), std::uint64_t{1} << 32);
  EXPECT_EQ(s.to_prefixes(), (std::vector<Ipv4Prefix>{P("0.0.0.0/0")}));
  s.subtract(0, 0);
  s.subtract(0xffffffffu, 0xffffffffu);
  EXPECT_EQ(s.size(), (std::uint64_t{1} << 32) - 2);
  EXPECT_FALSE(s.contains(Ipv4{0}));
  EXPECT_FALSE(s.contains(Ipv4{0xffffffffu}));
}

TEST(RangeSet, IpRangeRoundTrip) {
  IpSet s;
  s.add(P("203.0.113.11/32"));
  s.add(P("198.18.0.0/15"));
  s.add(*Ipv6Prefix::parse("2001:db8::/32"));
  auto r = capsule::to_ip_ranges(s);
  EXPECT_EQ(capsule::from_ip_ranges(r), s);
}

TEST(RangeSet, EdgesOfTheIpv6Space) {
  constexpr auto top = ~uint128{0};
  RangeSet6 s;
  s.add(0, top);
  EXPECT_EQ(s.to_prefixes(), std::vector<Ipv6Prefix>{*Ipv6Prefix::parse("::/0")});
  s.add(*Ipv6Prefix::parse("ffff::/16"));
  EXPECT_EQ(s.ranges().size(), 1u);
  s.subtract(top, top);
  s.subtract(0, 0);
  EXPECT_FALSE(s.contains(Ipv6{top}));
  EXPECT_FALSE(s.contains(Ipv6{0}));
  EXPECT_TRUE(s.contains(*Ipv6::parse("2600::1")));
  EXPECT_EQ(s.to_prefixes().size(), 254u);
}

TEST(IpSet, OneKindDoesNotOpenTheOther) {
  IpSet s;
  s.add(P("0.0.0.0/0"));
  EXPECT_FALSE(s.contains(*Ipv6::parse("::1")));
  EXPECT_FALSE(s.contains(*Ipv6::parse("2600::1")));
}
