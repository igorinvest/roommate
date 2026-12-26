#include <gtest/gtest.h>

#include "core/wire/packet.hpp"
#include "ipv6_packet.hpp"
#include "server/policy/access_rules.hpp"
#include "server/policy/destination.hpp"

using roommate::core::Ipv4;
using roommate::core::Ipv6;
using namespace roommate::server;

namespace {
bool special(const char* s) { return special_v4(*Ipv4::parse(s)); }
}

TEST(Destination, SpecialRangesRefused) {
  for (const char* a :
       {"0.0.0.0", "0.1.2.3", "10.0.0.1", "10.255.255.255", "100.64.0.1", "100.127.255.254", "127.0.0.1", "127.255.0.1",
        "169.254.169.254", "172.16.0.1", "172.31.255.255", "192.0.0.8", "192.168.0.1", "192.168.255.255", "224.0.0.1",
        "239.255.255.250", "240.0.0.1", "255.255.255.255"}) {
    EXPECT_TRUE(special(a)) << a;
  }
}

TEST(Destination, PublicAndEdgeAddressesAllowed) {
  for (const char* a : {"1.1.1.1", "8.8.8.8", "9.255.255.255", "11.0.0.0", "100.63.255.255", "100.128.0.0",
                        "126.255.255.255", "128.0.0.1", "169.253.255.255", "172.15.255.255", "172.32.0.0", "192.0.1.1",
                        "192.167.255.255", "192.169.0.0", "223.255.255.255", "203.0.113.10", "198.51.100.10"}) {
    EXPECT_FALSE(special(a)) << a;
  }
}

TEST(Destination, AuthorityIsAddressAndPort) {
  auto e = parse_authority("203.0.113.5:443");
  ASSERT_TRUE(e);
  EXPECT_EQ(e->addr, *Ipv4::parse("203.0.113.5"));
  EXPECT_EQ(e->port, 443);
  for (const char* bad : {"example.com:443", "203.0.113.5", "203.0.113.5:0", "203.0.113.5:65536", "::1:443",
                          "203.0.113.5:", ":443", "203.0.113.5:44x"}) {
    EXPECT_FALSE(parse_authority(bad)) << bad;
  }
}

TEST(Destination, NamedAuthority) {
  const auto d = parse_named_authority("Video.Example.:443");
  ASSERT_TRUE(d);
  EXPECT_EQ(d->name, "video.example");
  EXPECT_EQ(d->port, 443);
  EXPECT_TRUE(parse_named_authority("my_site.example:80"));
  for (const char* bad :
       {"video.example", "video.example:", "video.example:0", "video.example:65536", "video.example:44x", ":443",
        ".:443", "video..example:443", "localhost:443", "203.0.113.5:443", "[::1]:443", "::1:443", "a b.example:443",
        "user@video.example:443", "video.example/x:443", "-a.example:443"}) {
    EXPECT_FALSE(parse_named_authority(bad)) << bad;
  }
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

TEST(Destination6, OnlyThePublicInternet) {
  for (const char* a :
       {"::", "::1", "::7f00:1", "64:ff9b::7f00:1", "100::1", "1fff:ffff::1", "2001::1", "2001:0:4136:e378::1",
        "2001:1ff:ffff::1", "2001:db8::1", "2002:7f00:1::1", "2002:ffff::1", "3fff::1", "3fff:fff:ffff::1", "4000::1",
        "5f00::1", "fc00::1", "fd72:6f6f:6d6d:6174::1", "fd72:6f6f:6d6d:6175::1", "fe80::1", "fec0::1", "ff02::1",
        "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"}) {
    EXPECT_TRUE(special_v6(*Ipv6::parse(a))) << a;
  }
  for (const char* a : {"2000::1", "2001:200::1", "2001:db7:ffff::1", "2001:db9::1", "2003::1", "2600::1", "3ffe::1",
                        "3fff:1000::1"}) {
    EXPECT_FALSE(special_v6(*Ipv6::parse(a))) << a;
  }
}

TEST(Destination6, AnIpv4AddressInsideBracketsIsCheckedAsIpv4) {
  const auto d = parse_authority("[::ffff:127.0.0.1]:80");
  EXPECT_TRUE(!d || roommate::server::special(d->addr));
  EXPECT_FALSE(parse_authority("[2600::1]:0"));
}

TEST(Destination6, PacketsFollowThePortRules) {
  using roommate::test::packet6;
  using roommate::test::udp6;
  const char* me = "fd72:6f6f:6d6d:6174::a42:2";
  const char* site = "2600::1";
  PortRules rules;
  const auto open = [&](const std::vector<std::uint8_t>& p) { return packet_open(rules, {}, p); };
  // The port right after a fragment header, and only half of a port.
  auto fragment = [&](std::uint8_t protocol, std::uint16_t offset, std::uint8_t port, std::size_t size) {
    std::vector<std::uint8_t> body(8 + size, 0);
    body[0] = protocol;
    body[2] = static_cast<std::uint8_t>(offset << 3 >> 8);
    body[3] = static_cast<std::uint8_t>(offset << 3);
    if (size >= 4) {
      body[11] = port;
    }
    return packet6(me, site, 44, body);
  };
  EXPECT_TRUE(open(udp6(me, site, 443)));
  EXPECT_FALSE(open(udp6(me, site, 25)));
  EXPECT_TRUE(open(fragment(6, 0, 80, 16)));
  EXPECT_FALSE(open(fragment(6, 0, 25, 16)));
  EXPECT_FALSE(open(fragment(6, 0, 0, 3))) << "a first fragment must show its port";
  EXPECT_TRUE(open(fragment(6, 9, 25, 16))) << "a later one has none";
  // The port 25 behind an options header.
  std::vector<std::uint8_t> options(8 + 20, 0);
  options[0] = 6;
  options[11] = 25;
  EXPECT_FALSE(open(packet6(me, site, 60, options)));
  EXPECT_FALSE(open(packet6(me, site, 0, options)));

  for (int type = 0; type < 256; ++type) {
    std::vector<std::uint8_t> icmp(8, 0);
    icmp[0] = static_cast<std::uint8_t>(type);
    const bool wanted = (type >= 1 && type <= 4) || type == 128 || type == 129;
    EXPECT_EQ(open(packet6(me, site, 58, icmp)), wanted) << type;
  }
  EXPECT_FALSE(open(packet6(me, site, 58, {})));

  rules.only_allowed = true;
  EXPECT_FALSE(open(udp6(me, site, 22)));
  EXPECT_FALSE(open(packet6(me, site, 47, options)));
}

// Neighbours have public addresses, so nothing else would keep clients away from them.
TEST(Destination6, NetworksOfThisMachine) {
  const std::string none(32, '0');
  const auto line = [&](const std::string& to, const char* len, const std::string& via) {
    return to + " " + len + " " + none + " 00 " + via + " 00000400 00000001 00000000 00000001 eth0\n";
  };
  const auto set = local_networks_v6(line("26000001000000000000000000000000", "40", none) +
                                     line(none, "00", "26000001000000000000000000000001") + line(none, "00", none) +
                                     line("26000002000000000000000000000000", "40", "26000001000000000000000000000001") +
                                     line("2600000300000000000000000000000g", "40", none) + "junk\n");
  EXPECT_TRUE(set.contains(*Ipv6::parse("2600:1::99")));
  EXPECT_FALSE(set.contains(*Ipv6::parse("2600:1:0:1::1")));
  EXPECT_FALSE(set.contains(*Ipv6::parse("2600:2::1"))) << "that one is behind a router";
  EXPECT_EQ(set.ranges().size(), 1u);
  EXPECT_TRUE(local_networks_v6("").empty());
}
