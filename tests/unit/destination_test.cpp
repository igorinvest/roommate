#include <gtest/gtest.h>

#include "core/wire/packet.hpp"
#include "server/policy/destination.hpp"

using roommate::core::Ipv4;
using namespace roommate::server;

namespace {
bool special(const char* s) { return special_v4(*Ipv4::parse(s)); }
}

TEST(Destination, SpecialRangesRefused) {
  for (const char* a : {"0.0.0.0", "0.1.2.3", "10.0.0.1", "10.255.255.255", "100.64.0.1", "100.127.255.254",
                        "127.0.0.1", "127.255.0.1", "169.254.169.254", "172.16.0.1", "172.31.255.255", "192.0.0.8",
                        "192.168.0.1", "192.168.255.255", "224.0.0.1", "239.255.255.250", "240.0.0.1",
                        "255.255.255.255"}) {
    EXPECT_TRUE(special(a)) << a;
  }
}

TEST(Destination, PublicAndEdgeAddressesAllowed) {
  for (const char* a : {"1.1.1.1", "8.8.8.8", "9.255.255.255", "11.0.0.0", "100.63.255.255", "100.128.0.0",
                        "126.255.255.255", "128.0.0.1", "169.253.255.255", "172.15.255.255", "172.32.0.0",
                        "192.0.1.1", "192.167.255.255", "192.169.0.0", "223.255.255.255", "203.0.113.10",
                        "198.51.100.10"}) {
    EXPECT_FALSE(special(a)) << a;
  }
}

TEST(Destination, AuthorityIsAddressAndPort) {
  auto e = parse_authority("203.0.113.5:443");
  ASSERT_TRUE(e);
  EXPECT_EQ(e->addr, *Ipv4::parse("203.0.113.5"));
  EXPECT_EQ(e->port, 443);
  for (const char* bad : {"example.com:443", "203.0.113.5", "203.0.113.5:0", "203.0.113.5:65536", "[::1]:443",
                          "203.0.113.5:", ":443", "203.0.113.5:44x"}) {
    EXPECT_FALSE(parse_authority(bad)) << bad;
  }
}

TEST(Destination, StatusPerRefusal) {
  EXPECT_EQ(http_status(StreamRefusal::policy), 403);
  EXPECT_EQ(http_status(StreamRefusal::special), 403);
  EXPECT_EQ(http_status(StreamRefusal::own), 403);
  EXPECT_EQ(http_status(StreamRefusal::port), 403);
  EXPECT_EQ(http_status(StreamRefusal::login), 403);
  EXPECT_EQ(http_status(StreamRefusal::malformed), 400);
  EXPECT_EQ(http_status(StreamRefusal::limit), 429);
  EXPECT_EQ(http_status(StreamRefusal::rate), 429);
  EXPECT_EQ(http_status(StreamRefusal::connect), 502);
  EXPECT_EQ(http_status(StreamRefusal::timeout), 504);
}

TEST(Destination, PortsBlockedAndAllowed) {
  const auto site = *Ipv4::parse("203.0.113.7");
  const std::vector<Ipv4> dns{*Ipv4::parse("1.1.1.1")};
  PortRules rules;
  auto open = [&](Ipv4 a, std::uint16_t port) { return port_open(rules, dns, {a, port}); };
  EXPECT_FALSE(open(site, 25));
  EXPECT_TRUE(open(site, 22));
  EXPECT_TRUE(open(site, 53));

  rules.only_allowed = true;
  for (const std::uint16_t p : std::initializer_list<std::uint16_t>{80, 443, 587, 3478, 3481, 5230, 19309}) {
    EXPECT_TRUE(open(site, p)) << p;
  }
  for (const std::uint16_t p : std::initializer_list<std::uint16_t>{22, 25, 53, 3477, 3482, 5231}) {
    EXPECT_FALSE(open(site, p)) << p;
  }
  EXPECT_TRUE(open(dns[0], 53));
  EXPECT_FALSE(open(dns[0], 54));
  // Blocked wins over allowed.
  rules.blocked = {443};
  EXPECT_FALSE(open(site, 443));
}

TEST(Destination, PacketsFollowThePortRules) {
  namespace packet = roommate::core::packet;
  const auto to = [](std::uint16_t port) {
    return packet::build_udp_v4(*Ipv4::parse("10.66.0.2"), 40000, *Ipv4::parse("203.0.113.7"), port,
                                std::vector<std::uint8_t>(8, 1));
  };
  PortRules rules;
  auto open = [&](const std::vector<std::uint8_t>& p) { return packet_open(rules, {}, p); };
  auto gre = to(443);
  gre[9] = 47;
  auto ping = to(443);
  ping[9] = packet::proto_icmp;
  auto later = to(22);
  later[7] = 1;
  EXPECT_FALSE(open(to(25)));
  EXPECT_TRUE(open(to(22)));
  EXPECT_TRUE(open(gre));

  rules.only_allowed = true;
  EXPECT_TRUE(open(to(443)));
  EXPECT_FALSE(open(to(22)));
  EXPECT_FALSE(open(gre));
  EXPECT_TRUE(open(ping));
  EXPECT_TRUE(open(later));
  EXPECT_FALSE(open({}));
}
