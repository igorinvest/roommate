#include <gtest/gtest.h>

#include <unistd.h>

#include "platform/macos/client_net.hpp"

using namespace roommate::platform::mac;

TEST(MacPlatform, DefaultRouteIsReadable) {
  auto gw = route_get(roommate::core::Ipv4{0}, true);
  if (!gw) {
    GTEST_SKIP();
  }
  EXPECT_TRUE(gw->addr || gw->ifindex != 0);
}

TEST(MacPlatform, HostRouteLookupMatchesDefaultWithoutTunnel) {
  auto def = route_get(roommate::core::Ipv4{0}, true);
  auto host = route_get(*roommate::core::Ipv4::parse("192.0.2.1"), false);
  if (!def || !host) {
    GTEST_SKIP();
  }
  EXPECT_EQ(def->ifindex, host->ifindex);
}

TEST(MacPlatform, GatewayLineRoundTrip) {
  Gateway gw{roommate::core::Ipv4::parse("192.168.1.1"), 7};
  auto line = gateway_line(gw);
  auto sp = line.find(' ');
  auto back = parse_gateway(line.substr(0, sp), line.substr(sp + 1));
  ASSERT_TRUE(back);
  EXPECT_EQ(back->addr, gw.addr);
  EXPECT_EQ(back->ifindex, 7u);
  auto link = parse_gateway("-", "4");
  ASSERT_TRUE(link);
  EXPECT_FALSE(link->addr);
  EXPECT_FALSE(parse_gateway("-", "x"));
  EXPECT_FALSE(parse_gateway("nope", "1"));
}

TEST(MacPlatform, UtunNeedsRoot) {
  if (::geteuid() == 0) {
    GTEST_SKIP();
  }
  auto t = open_utun();
  EXPECT_FALSE(t);
}

TEST(MacPlatform, SystemDnsReadable) {
  auto servers = DnsOverride::system_servers("test");
  for (auto s : servers) {
    EXPECT_NE(s.value, 0u);
  }
}
