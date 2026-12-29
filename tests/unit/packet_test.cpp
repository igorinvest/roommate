#include <gtest/gtest.h>

#include "core/wire/packet.hpp"
#include "ipv6_packet.hpp"

using namespace roommate::core;
namespace test = roommate::test;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }

std::uint16_t full_sum(std::span<const std::uint8_t> p) {
  std::uint32_t sum = 0;
  for (std::size_t i = 0; i + 1 < p.size(); i += 2) {
    sum += static_cast<std::uint32_t>((p[i] << 8) | p[i + 1]);
  }
  if (p.size() % 2 != 0) {
    sum += static_cast<std::uint32_t>(p.back() << 8);
  }
  while ((sum >> 16) != 0) {
    sum = (sum & 0xffffu) + (sum >> 16);
  }
  return static_cast<std::uint16_t>(sum);
}

bool ip_ok(std::span<const std::uint8_t> p) { return full_sum(p.first(20)) == 0xffff; }

bool l4_ok(std::span<const std::uint8_t> p) {
  std::vector<std::uint8_t> pseudo(p.begin() + 12, p.begin() + 20);
  const auto len = p.size() - 20;
  pseudo.push_back(0);
  pseudo.push_back(p[9]);
  pseudo.push_back(static_cast<std::uint8_t>(len >> 8));
  pseudo.push_back(static_cast<std::uint8_t>(len));
  pseudo.insert(pseudo.end(), p.begin() + 20, p.end());
  return full_sum(pseudo) == 0xffff;
}

std::vector<std::uint8_t> tcp_packet() {
  auto u = packet::build_udp_v4(A("10.66.0.2"), 40000, A("198.18.0.7"), 443, std::vector<std::uint8_t>(37, 0xab));
  u[9] = packet::proto_tcp;
  std::vector<std::uint8_t> p(u.begin(), u.begin() + 20);
  std::vector<std::uint8_t> tcp(20, 0);
  tcp[0] = 0x9c;
  tcp[1] = 0x40;
  tcp[3] = 0xbb;
  tcp[12] = 0x50;
  tcp[13] = 0x18;
  p.insert(p.end(), tcp.begin(), tcp.end());
  p.insert(p.end(), 37, 0xab);
  p[2] = static_cast<std::uint8_t>(p.size() >> 8);
  p[3] = static_cast<std::uint8_t>(p.size());
  p[10] = p[11] = 0;
  auto ic = static_cast<std::uint16_t>(~full_sum(std::span(p).first(20)));
  p[10] = static_cast<std::uint8_t>(ic >> 8);
  p[11] = static_cast<std::uint8_t>(ic);
  std::vector<std::uint8_t> pseudo(p.begin() + 12, p.begin() + 20);
  pseudo.push_back(0);
  pseudo.push_back(packet::proto_tcp);
  pseudo.push_back(0);
  pseudo.push_back(static_cast<std::uint8_t>(p.size() - 20));
  pseudo.insert(pseudo.end(), p.begin() + 20, p.end());
  auto tc = static_cast<std::uint16_t>(~full_sum(pseudo));
  p[36] = static_cast<std::uint8_t>(tc >> 8);
  p[37] = static_cast<std::uint8_t>(tc);
  return p;
}

}

TEST(Packet, BuildUdpHasValidChecksums) {
  auto p = packet::build_udp_v4(A("10.66.0.1"), 53, A("10.66.0.2"), 5353, std::vector<std::uint8_t>(33, 7));
  ASSERT_EQ(p.size(), 61u);
  EXPECT_TRUE(ip_ok(p));
  EXPECT_TRUE(l4_ok(p));
  auto u = packet::udp_v4(p);
  ASSERT_TRUE(u);
  EXPECT_EQ(u->src, A("10.66.0.1"));
  EXPECT_EQ(u->dst_port, 5353);
  EXPECT_EQ(u->payload.size(), 33u);
}

TEST(Packet, RewriteUdpKeepsChecksumsValid) {
  auto p = packet::build_udp_v4(A("10.66.0.2"), 40000, A("198.18.0.7"), 443, std::vector<std::uint8_t>(101, 0x5a));
  ASSERT_TRUE(packet::set_dst_v4(p, A("203.0.113.10")));
  EXPECT_EQ(*packet::dst_v4(p), A("203.0.113.10"));
  EXPECT_TRUE(ip_ok(p));
  EXPECT_TRUE(l4_ok(p));
  ASSERT_TRUE(packet::set_src_v4(p, A("198.18.255.254")));
  EXPECT_TRUE(ip_ok(p));
  EXPECT_TRUE(l4_ok(p));
}

TEST(Packet, RewriteTcpKeepsChecksumsValid) {
  auto p = tcp_packet();
  ASSERT_TRUE(ip_ok(p));
  ASSERT_TRUE(l4_ok(p));
  ASSERT_TRUE(packet::set_dst_v4(p, A("203.0.113.10")));
  EXPECT_TRUE(ip_ok(p));
  EXPECT_TRUE(l4_ok(p));
  ASSERT_TRUE(packet::set_src_v4(p, A("1.2.3.4")));
  EXPECT_TRUE(ip_ok(p));
  EXPECT_TRUE(l4_ok(p));
}

TEST(Packet, RewriteUdpWithoutChecksumLeavesItZero) {
  auto p = packet::build_udp_v4(A("10.66.0.2"), 1, A("198.18.0.7"), 2, std::vector<std::uint8_t>(4, 1));
  p[26] = p[27] = 0;
  ASSERT_TRUE(packet::set_dst_v4(p, A("203.0.113.10")));
  EXPECT_EQ(p[26], 0);
  EXPECT_EQ(p[27], 0);
  EXPECT_TRUE(ip_ok(p));
}

TEST(Packet, RewriteLaterFragmentTouchesOnlyIpHeader) {
  auto p = packet::build_udp_v4(A("10.66.0.2"), 1, A("198.18.0.7"), 2, std::vector<std::uint8_t>(16, 1));
  p[6] = 0x00;
  p[7] = 0x10;
  p[10] = p[11] = 0;
  auto ic = static_cast<std::uint16_t>(~full_sum(std::span(p).first(20)));
  p[10] = static_cast<std::uint8_t>(ic >> 8);
  p[11] = static_cast<std::uint8_t>(ic);
  const auto tail = std::vector<std::uint8_t>(p.begin() + 20, p.end());
  ASSERT_TRUE(packet::set_dst_v4(p, A("203.0.113.10")));
  EXPECT_TRUE(ip_ok(p));
  EXPECT_EQ(std::vector<std::uint8_t>(p.begin() + 20, p.end()), tail);
  EXPECT_FALSE(packet::udp_v4(p));
}

TEST(Packet, RewriteRejectsNonIpv4) {
  std::vector<std::uint8_t> v6(40, 0);
  v6[0] = 0x60;
  EXPECT_FALSE(packet::set_dst_v4(v6, A("1.2.3.4")));
  std::vector<std::uint8_t> tiny(10, 0x45);
  EXPECT_FALSE(packet::set_src_v4(tiny, A("1.2.3.4")));
}

TEST(Packet, DestinationPortOfTcpAndUdp) {
  auto udp = packet::build_udp_v4(A("10.66.0.2"), 40000, A("203.0.113.7"), 25, std::vector<std::uint8_t>(8, 1));
  EXPECT_EQ(packet::dst_port_v4(udp), 25);
  EXPECT_EQ(packet::dst_port_v4(tcp_packet()), 0xbb);
  // A first fragment too short for the whole TCP header still names its port.
  auto tiny = tcp_packet();
  tiny.resize(28);
  EXPECT_EQ(packet::dst_port_v4(tiny), 0xbb);
  // Later fragments have none, and neither do other protocols.
  auto later = udp;
  later[7] = 1;
  EXPECT_FALSE(packet::dst_port_v4(later));
  auto icmp = udp;
  icmp[9] = packet::proto_icmp;
  EXPECT_FALSE(packet::dst_port_v4(icmp));
  EXPECT_FALSE(packet::dst_port_v4(std::span(udp).first(22)));
}

TEST(Packet, RefusalResetsTcp) {
  auto syn = tcp_packet();
  syn[32] = 0x50;
  syn[33] = 0x02;
  std::fill(syn.begin() + 24, syn.begin() + 32, std::uint8_t{0});
  syn[27] = 9;
  const auto r = packet::refusal_v4(syn);
  ASSERT_EQ(r.size(), 40u);
  EXPECT_TRUE(ip_ok(r) && l4_ok(r));
  EXPECT_EQ(packet::src_v4(r), packet::dst_v4(syn));
  EXPECT_EQ(packet::dst_v4(r), packet::src_v4(syn));
  EXPECT_EQ(r[33], 0x14);
  EXPECT_EQ(r[31], 9 + (syn.size() - 40) + 1);
  // On a connection that was open, the reset carries the number the app expects.
  syn[33] = 0x10;
  syn[31] = 77;
  const auto open = packet::refusal_v4(syn);
  EXPECT_EQ(open[33], 0x04);
  EXPECT_EQ(open[27], 77);
  EXPECT_TRUE(l4_ok(open));
}

TEST(Packet, RefusalForUdpQuotesThePacket) {
  const auto u = packet::build_udp_v4(A("10.66.0.2"), 40000, A("198.18.0.7"), 443, std::vector<std::uint8_t>(64, 1));
  const auto r = packet::refusal_v4(u);
  ASSERT_EQ(r.size(), 56u);
  EXPECT_TRUE(ip_ok(r));
  EXPECT_EQ(full_sum(std::span(r).subspan(20)), 0xffff);
  EXPECT_EQ(r[9], packet::proto_icmp);
  EXPECT_EQ(r[20], 3);
  EXPECT_EQ(r[21], 3);
  EXPECT_TRUE(std::equal(u.begin(), u.begin() + 28, r.begin() + 28));
}

TEST(Packet, ARefusalOrAFragmentIsNotRefused) {
  auto p = tcp_packet();
  p[33] = 0x04;
  EXPECT_TRUE(packet::refusal_v4(p).empty());
  auto u = packet::build_udp_v4(A("10.66.0.2"), 1, A("198.18.0.7"), 2, std::vector<std::uint8_t>(16, 1));
  EXPECT_TRUE(packet::refusal_v4(packet::refusal_v4(u)).empty());
  u[7] = 8;
  EXPECT_TRUE(packet::refusal_v4(u).empty());
  EXPECT_TRUE(packet::refusal_v4(std::span(u).first(12)).empty());
}

TEST(Packet6, RewriteKeepsTheChecksumValid) {
  auto u = test::udp6("fd00::2", "fd00:1::7", 443, 31);
  ASSERT_EQ(test::sum6(u, packet::proto_udp), 0xffff);
  ASSERT_TRUE(packet::set_dst(u, *Ipv6::parse("2600:1234::5")));
  EXPECT_EQ(packet::dst(u), Ip(*Ipv6::parse("2600:1234::5")));
  ASSERT_TRUE(packet::set_src(u, *Ipv6::parse("fd00:ffff::ffff")));
  EXPECT_EQ(test::sum6(u, packet::proto_udp), 0xffff);
  auto t = test::tcp6("fd00::2", "fd00:1::7", 443, 0x10, 5, 6);
  ASSERT_TRUE(packet::set_dst(t, *Ipv6::parse("2600:1234::5")));
  EXPECT_EQ(test::sum6(t, packet::proto_tcp), 0xffff);
}

TEST(Packet6, AnAddressOfTheOtherKindIsNotSet) {
  auto six = test::udp6("fd00::2", "fd00:1::7", 443);
  auto four = packet::build_udp_v4(A("10.66.0.2"), 1, A("198.18.0.7"), 2, std::vector<std::uint8_t>(60, 1));
  const auto six_before = six;
  const auto four_before = four;
  EXPECT_FALSE(packet::set_dst(six, A("1.2.3.4")));
  EXPECT_FALSE(packet::set_dst(four, *Ipv6::parse("2600::1")));
  EXPECT_EQ(six, six_before);
  EXPECT_EQ(four, four_before);
}

TEST(Packet6, CutPacketsAreLeftAlone) {
  const auto whole = test::udp6("fd00::2", "fd00:1::7", 443);
  for (std::size_t n = 0; n < 48; ++n) {
    auto cut = whole;
    cut.resize(n);
    EXPECT_FALSE(packet::set_dst(cut, *Ipv6::parse("2600::1"))) << n;
    EXPECT_TRUE(packet::refusal(cut).empty()) << n;
    EXPECT_EQ(packet::dst(cut).has_value(), n >= 40) << n;
  }
}

TEST(Packet6, HeadersThatCouldHideThePortAreNotRead) {
  for (const std::uint8_t next : std::initializer_list<std::uint8_t>{0, 43, 60, 135, 139, 140}) {
    std::vector<std::uint8_t> body(32, 0);
    body[0] = packet::proto_udp;
    EXPECT_FALSE(packet::payload_v6(test::packet6("fd00::2", "2600::1", next, body))) << int{next};
    // Behind a fragment header too.
    std::vector<std::uint8_t> fragment(40, 0);
    fragment[0] = next;
    EXPECT_FALSE(packet::payload_v6(test::packet6("fd00::2", "2600::1", 44, fragment))) << int{next};
  }
  std::vector<std::uint8_t> twice(40, 0);
  twice[0] = 44;
  EXPECT_FALSE(packet::payload_v6(test::packet6("fd00::2", "2600::1", 44, twice)));
  EXPECT_FALSE(packet::payload_v6(test::packet6("fd00::2", "2600::1", 44, std::vector<std::uint8_t>(7, 0))));
}

TEST(Packet6, RefusalOfTcpAndUdp) {
  const auto syn = test::tcp6("fd00::2", "2600::1", 443, 0x02, 9);
  const auto reset = packet::refusal(syn);
  ASSERT_EQ(reset.size(), 60u);
  EXPECT_EQ(test::sum6(reset, packet::proto_tcp), 0xffff);
  EXPECT_EQ(packet::src(reset), packet::dst(syn));
  EXPECT_EQ(packet::dst(reset), packet::src(syn));
  EXPECT_EQ(reset[53], 0x14);
  EXPECT_EQ(reset[51], 10);
  EXPECT_TRUE(packet::refusal(reset).empty());

  const auto big = test::udp6("fd00::2", "2600::1", 443, 1400);
  const auto icmp = packet::refusal(big);
  ASSERT_EQ(icmp.size(), 1280u);
  EXPECT_EQ(test::sum6(icmp, packet::proto_icmp6), 0xffff);
  EXPECT_EQ(icmp[40], 1);
  EXPECT_EQ(icmp[41], 4);
  EXPECT_TRUE(packet::refusal(icmp).empty());
}

TEST(Packet, OnlyAnIcmpErrorQuotesAPacket) {
  const auto u = packet::build_udp_v4(A("10.66.0.2"), 5000, A("203.0.113.1"), 443, std::vector<std::uint8_t>(9));
  auto error = packet::refusal_v4(u);
  const auto quoted = packet::quoted_v4(error);
  ASSERT_FALSE(quoted.empty());
  EXPECT_EQ(packet::src_v4(quoted), A("10.66.0.2"));
  const auto before = error;
  ASSERT_TRUE(packet::set_src_v4(quoted, A("198.19.0.1")));
  packet::renew_icmp_v4(error);
  EXPECT_NE(error, before);
  EXPECT_EQ(full_sum(std::span(error).subspan(20)), 0xffff);
  auto plain = u;
  EXPECT_TRUE(packet::quoted_v4(plain).empty());
  auto echo = before;
  echo[20] = 8;
  EXPECT_TRUE(packet::quoted_v4(echo).empty());
  for (std::size_t n = 0; n < 48; ++n) {
    EXPECT_TRUE(packet::quoted_v4(std::span(error).first(n)).empty()) << n;
  }
}

TEST(Packet, PortsAreNotReadFromLaterFragmentsOrPastTheEnd) {
  auto u = packet::build_udp_v4(A("10.66.0.2"), 5000, A("203.0.113.1"), 443, std::vector<std::uint8_t>(9));
  ASSERT_TRUE(packet::ports_v4(u));
  EXPECT_EQ(packet::ports_v4(u)->dst, 443);
  u[7] = 5;
  ASSERT_TRUE(packet::ports_v4(u));
  EXPECT_EQ(packet::ports_v4(u)->dst, 0);
  EXPECT_FALSE(packet::ports_v4(std::span(u).first(19)));
}
