#include <gtest/gtest.h>

#include "core/base/net.hpp"

using roommate::core::Endpoint;
using roommate::core::Ipv4;
using roommate::core::Ipv4Prefix;

TEST(Net, ParsesIpv4) {
  auto a = Ipv4::parse("10.66.0.1");
  ASSERT_TRUE(a);
  EXPECT_EQ(a->value, 0x0a420001u);
  EXPECT_EQ(a->str(), "10.66.0.1");
  for (auto bad : {"", "1.2.3", "1.2.3.4.5", "256.1.1.1", "01.2.3.4", "1..2.3", "a.b.c.d", "1.2.3.4 "}) {
    EXPECT_FALSE(Ipv4::parse(bad)) << bad;
  }
}

TEST(Net, Prefix) {
  auto p = Ipv4Prefix::parse("10.66.0.7/24");
  ASSERT_TRUE(p);
  EXPECT_EQ(p->network().str(), "10.66.0.0");
  EXPECT_EQ(p->last().str(), "10.66.0.255");
  EXPECT_EQ(p->size(), 256u);
  EXPECT_TRUE(p->contains(*Ipv4::parse("10.66.0.200")));
  EXPECT_FALSE(p->contains(*Ipv4::parse("10.66.1.0")));
  auto all = Ipv4Prefix::parse("0.0.0.0/0");
  ASSERT_TRUE(all);
  EXPECT_TRUE(all->contains(*Ipv4::parse("203.0.113.5")));
  EXPECT_FALSE(Ipv4Prefix::parse("10.0.0.0/33"));
  EXPECT_FALSE(Ipv4Prefix::parse("10.0.0.0"));
}

TEST(Net, Endpoint) {
  auto e = Endpoint::parse("127.0.0.1:8080");
  ASSERT_TRUE(e);
  EXPECT_EQ(e->port, 8080);
  EXPECT_EQ(e->str(), "127.0.0.1:8080");
  EXPECT_FALSE(Endpoint::parse("127.0.0.1:65536"));
  EXPECT_FALSE(Endpoint::parse("127.0.0.1"));
}
