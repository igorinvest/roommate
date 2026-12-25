#include <vector>

#include <gtest/gtest.h>

#include "core/wire/capsule.hpp"
#include "core/io/loop.hpp"
#include "core/tunnel/tunnel.hpp"

using namespace std::chrono_literals;
namespace cap = roommate::core::capsule;
using roommate::core::Loop;
using roommate::core::Tunnel;
using roommate::core::TunnelCallbacks;
using roommate::core::WsPipe;

namespace {

std::vector<std::uint8_t> ipv4_udp(std::size_t payload, std::uint8_t tag) {
  std::vector<std::uint8_t> p(28 + payload, tag);
  p[0] = 0x45;
  p[9] = 17;
  p[2] = static_cast<std::uint8_t>(p.size() >> 8);
  p[3] = static_cast<std::uint8_t>(p.size());
  p[6] = 0;
  p[7] = 0;
  return p;
}

struct Link {
  std::unique_ptr<Loop> loop = std::move(Loop::create()).value();
  std::vector<std::vector<std::uint8_t>> wire;
  std::vector<std::vector<std::uint8_t>> received;
  std::vector<cap::AssignedAddress> addrs;
  std::vector<cap::IpRange> routes;
  Tunnel rx{TunnelCallbacks{
      [this](std::span<const std::uint8_t> p) { received.emplace_back(p.begin(), p.end()); },
      [this](std::vector<cap::AssignedAddress> a) { addrs = std::move(a); },
      [this](std::vector<cap::IpRange> r) { routes = std::move(r); }}};
  WsPipe pipe{*loop, [this](std::span<const std::uint8_t> m) {
                wire.emplace_back(m.begin(), m.end());
                return true;
              }};
  Tunnel tx{TunnelCallbacks{}};

  Link() { tx.set_pipe(&pipe); }

  void settle() {
    roommate::core::Timer t(*loop);
    t.start(5ms, [this] { loop->stop(); });
    loop->run();
    for (const auto& m : wire) {
      EXPECT_TRUE(rx.on_message(m));
    }
  }
};

class Padder final : public roommate::core::TrafficShaping {
public:
  std::size_t padding_for(const roommate::core::packet::Meta& m, roommate::core::Direction) override {
    return m.protocol == 17 ? 50 : 0;
  }
};

}

TEST(Tunnel, ControlCapsulesArrive) {
  Link l;
  const std::vector<cap::AssignedAddress> a = {{0, cap::IpAddress::v4(*roommate::core::Ipv4::parse("10.66.0.2")), 32}};
  const std::vector<cap::IpRange> r = {
      {cap::IpAddress::v4(roommate::core::Ipv4{0}), cap::IpAddress::v4(roommate::core::Ipv4{0xffffffffu}), 0}};
  l.tx.send_address_assign(a);
  l.tx.send_routes(r);
  l.settle();
  EXPECT_EQ(l.addrs, a);
  EXPECT_EQ(l.routes, r);
}

TEST(Tunnel, PacketsInOneLoopTurnShareOneMessage) {
  Link l;
  for (std::uint8_t i = 0; i < 10; ++i) {
    ASSERT_TRUE(l.tx.send_packet(ipv4_udp(100, i)));
  }
  l.settle();
  EXPECT_EQ(l.wire.size(), 1u);
  ASSERT_EQ(l.received.size(), 10u);
  for (std::uint8_t i = 0; i < 10; ++i) {
    EXPECT_EQ(l.received[i], ipv4_udp(100, i));
  }
}

TEST(Tunnel, LargeBatchesFlushAtThreshold) {
  Link l;
  for (int i = 0; i < 40; ++i) {
    l.tx.send_packet(ipv4_udp(1200, static_cast<std::uint8_t>(i)));
  }
  l.settle();
  EXPECT_GE(l.wire.size(), 3u);
  for (std::size_t i = 0; i + 1 < l.wire.size(); ++i) {
    EXPECT_GE(l.wire[i].size(), 16384u);
    EXPECT_LT(l.wire[i].size(), 16384u + 1300u);
  }
  EXPECT_EQ(l.received.size(), 40u);
}

TEST(Tunnel, PaddingFromShapingIsSkippedByReceiver) {
  Link l;
  Tunnel padded{TunnelCallbacks{}, std::make_shared<Padder>()};
  padded.set_pipe(&l.pipe);
  padded.send_packet(ipv4_udp(10, 1));
  l.settle();
  ASSERT_EQ(l.wire.size(), 1u);
  EXPECT_EQ(l.wire[0].size(), cap::datagram_size(38) + 50 + 5);
  ASSERT_EQ(l.received.size(), 1u);
  EXPECT_EQ(l.received[0], ipv4_udp(10, 1));
}

TEST(Tunnel, MalformedMessageDroppedWhole) {
  Link l;
  std::vector<std::uint8_t> msg;
  cap::append_datagram(msg, ipv4_udp(10, 1));
  cap::append_datagram(msg, ipv4_udp(10, 2));
  msg.resize(msg.size() - 3);
  EXPECT_FALSE(l.rx.on_message(msg));
  EXPECT_TRUE(l.received.empty());
  EXPECT_EQ(l.rx.stats().malformed, 1u);
}

TEST(Tunnel, NoPipeDropsAndCounts) {
  Tunnel t{TunnelCallbacks{}};
  EXPECT_FALSE(t.send_packet(ipv4_udp(10, 1)));
  EXPECT_EQ(t.stats().dropped_out, 1u);
}

TEST(Packet, InspectsTcpClientHello) {
  std::vector<std::uint8_t> p(40 + 6, 0);
  p[0] = 0x45;
  p[9] = 6;
  p[20 + 1] = 0x99;
  p[20 + 2] = 0x01;
  p[20 + 3] = 0xbb;
  p[20 + 12] = 0x50;
  p[20 + 13] = 0x18;
  p[40] = 0x16;
  p[41] = 0x03;
  p[42] = 0x01;
  p[45] = 0x01;
  auto m = roommate::core::packet::inspect(p);
  ASSERT_TRUE(m);
  EXPECT_EQ(m->protocol, 6);
  EXPECT_EQ(m->dst_port, 443);
  EXPECT_EQ(m->tcp_flags, 0x18);
  EXPECT_EQ(m->payload_size, 6u);
  EXPECT_TRUE(m->payload_starts_tls_handshake);
  EXPECT_FALSE(roommate::core::packet::inspect(std::vector<std::uint8_t>{0x45, 0, 0}));
}

TEST(Tunnel, RealityShapingBucketsBatches) {
  roommate::core::ShapingParams p;
  p.quantum = 64;
  p.small_batch = 200;
  p.handshake_floor = 1000;
  p.handshake_jitter = 0;
  auto loop = std::move(Loop::create()).value();
  std::vector<std::size_t> sizes;
  std::vector<std::vector<std::uint8_t>> received;
  Tunnel rx{TunnelCallbacks{[&](std::span<const std::uint8_t> pk) { received.emplace_back(pk.begin(), pk.end()); },
                            nullptr, nullptr}};
  std::vector<std::vector<std::uint8_t>> wire;
  WsPipe pipe{*loop, [&](std::span<const std::uint8_t> m) {
                wire.emplace_back(m.begin(), m.end());
                return true;
              }};
  Tunnel tx{TunnelCallbacks{}, roommate::core::make_shaping_reality(p)};
  tx.set_pipe(&pipe);
  auto run = [&] {
    roommate::core::Timer t(*loop);
    t.start(5ms, [&] { loop->stop(); });
    loop->run();
  };
  ASSERT_TRUE(tx.send_packet(ipv4_udp(20, 1)));
  run();
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(tx.send_packet(ipv4_udp(20, 2)));
  }
  run();
  ASSERT_EQ(wire.size(), 2u);
  EXPECT_LE(wire[0].size(), 200u);
  EXPECT_GE(wire[1].size(), 995u);
  EXPECT_LE(wire[1].size(), 1000u);
  for (const auto& m : wire) {
    EXPECT_TRUE(rx.on_message(m));
  }
  EXPECT_EQ(received.size(), 5u);
}
