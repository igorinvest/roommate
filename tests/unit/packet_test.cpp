#include <gtest/gtest.h>

#include "core/wire/packet.hpp"

using namespace roommate::core;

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
