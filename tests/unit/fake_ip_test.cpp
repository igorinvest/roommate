#include <gtest/gtest.h>

#include "server/dns/fake_ip.hpp"

using namespace roommate::core;
using roommate::server::FakePool;
using std::chrono::milliseconds;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }

}

TEST(FakePool, MapsBothWaysAndReuses) {
  FakePool pool(*Ipv4Prefix::parse("198.18.0.0/15"));
  EXPECT_EQ(pool.capacity(), 131070u);
  auto f1 = pool.map(A("203.0.113.10"), "svc-a", milliseconds(1));
  auto f2 = pool.map(A("203.0.113.11"), "svc-b", milliseconds(2));
  ASSERT_TRUE(f1 && f2);
  EXPECT_NE(*f1, *f2);
  EXPECT_TRUE(Ipv4Prefix::parse("198.18.0.0/15")->contains(f1->v4()));
  EXPECT_NE(*f1, A("198.18.0.0"));
  EXPECT_EQ(pool.map(A("203.0.113.10"), "svc-c", milliseconds(3)), f1);
  auto hit = pool.real_for(*f1, milliseconds(4));
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->real, A("203.0.113.10"));
  EXPECT_EQ(*hit->service, "svc-c");
  EXPECT_EQ(pool.fake_for(A("203.0.113.11"), milliseconds(5)), f2);
  const Ipv4 unused{f2->v4().value ^ 0x100};
  EXPECT_FALSE(pool.real_for(unused, milliseconds(6)));
  EXPECT_FALSE(pool.fake_for(A("1.1.1.1"), milliseconds(6)));
}

TEST(FakePool, EvictsLeastRecentlyUsedWhenFull) {
  FakePool pool(*Ipv4Prefix::parse("198.18.0.0/30"));
  ASSERT_EQ(pool.capacity(), 2u);
  auto f1 = pool.map(A("1.0.0.1"), "s", milliseconds(1));
  auto f2 = pool.map(A("1.0.0.2"), "s", milliseconds(2));
  ASSERT_TRUE(f1 && f2);
  ASSERT_TRUE(pool.real_for(*f1, milliseconds(3)));
  auto f3 = pool.map(A("1.0.0.3"), "s", milliseconds(4));
  ASSERT_TRUE(f3);
  EXPECT_EQ(*f3, *f2);
  EXPECT_FALSE(pool.fake_for(A("1.0.0.2"), milliseconds(5)));
  EXPECT_EQ(pool.fake_for(A("1.0.0.1"), milliseconds(5)), f1);
  EXPECT_EQ(pool.size(), 2u);
}

// Two servers one after the other: what an app remembers from the first must not be another site now.
TEST(FakePool, ANewPoolDoesNotStartWithTheSameAddresses) {
  const auto range = *Ipv4Prefix::parse("198.18.0.0/15");
  int same = 0;
  for (int i = 0; i < 8; ++i) {
    FakePool before(range), after(range);
    same += before.map(A("1.0.0.1"), "s", milliseconds(1)) == after.map(A("1.0.0.2"), "s", milliseconds(1)) ? 1 : 0;
  }
  EXPECT_LT(same, 8);
}

TEST(FakePool, ExpiresIdle) {
  FakePool pool(*Ipv4Prefix::parse("198.18.0.0/24"));
  auto f1 = pool.map(A("1.0.0.1"), "s", milliseconds(10));
  pool.map(A("1.0.0.2"), "s", milliseconds(20));
  pool.fake_for(A("1.0.0.1"), milliseconds(30));
  EXPECT_EQ(pool.expire(milliseconds(25)), 1u);
  EXPECT_EQ(pool.size(), 1u);
  EXPECT_EQ(pool.fake_for(A("1.0.0.1"), milliseconds(40)), f1);
  EXPECT_EQ(pool.expire(milliseconds(100)), 1u);
  EXPECT_EQ(pool.size(), 0u);
}

TEST(FakePool, Ipv6AddressesOnlyWithTheirOwnRange) {
  const auto range = *Ipv4Prefix::parse("198.18.0.0/30");
  const auto range6 = *Ipv6Prefix::parse("fd00:1::/64");
  const Ip site = *Ipv6::parse("2600::1");
  FakePool without(range);
  EXPECT_FALSE(without.map(site, "s", milliseconds(1)));
  EXPECT_EQ(without.size(), 0u);

  FakePool pool(range, range6);
  const auto six = pool.map(site, "s", milliseconds(1));
  ASSERT_TRUE(six && six->is_v6());
  EXPECT_TRUE(range6.contains(six->v6()));
  ASSERT_TRUE(pool.real_for(*six, milliseconds(2)));
  // The IPv4 placeholder with the same number belongs to nobody, and must not lead to an IPv6 site.
  const Ip four = Ipv4{range.addr.value | static_cast<std::uint32_t>(six->value)};
  EXPECT_FALSE(pool.real_for(four, milliseconds(2)));
  EXPECT_FALSE(pool.real_for(Ipv6{six->value + (uint128{1} << 32)}, milliseconds(2)));
  // Both kinds share the numbers: the oldest makes room.
  pool.map(A("1.0.0.1"), "s", milliseconds(3));
  pool.map(A("1.0.0.2"), "s", milliseconds(4));
  EXPECT_FALSE(pool.real_for(*six, milliseconds(5)));
  EXPECT_EQ(pool.size(), 2u);
}
