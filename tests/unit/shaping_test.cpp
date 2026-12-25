#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "core/tunnel/shaping.hpp"

using namespace roommate::core;

namespace {

packet::Meta tcp(std::uint16_t src, std::uint16_t dst, std::size_t payload, bool hello = false,
                 std::uint8_t flags = 0x18) {
  packet::Meta m;
  m.version = 4;
  m.protocol = packet::proto_tcp;
  m.header_size = 40;
  m.payload_size = payload;
  m.size = m.header_size + payload;
  m.src_port = src;
  m.dst_port = dst;
  m.tcp_flags = flags;
  m.payload_starts_tls_handshake = hello;
  return m;
}

ShapingParams fixed() {
  ShapingParams p;
  p.quantum = 64;
  p.handshake_packets = 4;
  p.handshake_floor = 1000;
  p.handshake_jitter = 0;
  p.burst_bytes = 1u << 20;
  p.handshake_reserve = 0;
  return p;
}

}

TEST(Shaping, OffAddsNothing) {
  auto s = make_shaping_off();
  EXPECT_EQ(s->padding_for(tcp(40000, 443, 517, true), Direction::to_peer), 0u);
}

TEST(Shaping, RoundsOrdinaryPacketsToQuantum) {
  auto s = make_shaping_reality(fixed());
  const auto m = tcp(40000, 80, 100);
  EXPECT_EQ(m.size + s->padding_for(m, Direction::to_peer), 192u);
  const auto exact = tcp(40000, 80, 24);
  EXPECT_EQ(s->padding_for(exact, Direction::to_peer), 0u);
}

TEST(Shaping, PadsFirstHandshakePacketsOfOutgoingFlow) {
  auto s = make_shaping_reality(fixed());
  const auto hello = tcp(40000, 443, 517, true);
  EXPECT_EQ(hello.size + s->padding_for(hello, Direction::to_peer), 1000u);
  for (int i = 0; i < 3; ++i) {
    const auto m = tcp(40000, 443, 60);
    EXPECT_EQ(m.size + s->padding_for(m, Direction::to_peer), 1000u);
  }
  const auto later = tcp(40000, 443, 60);
  EXPECT_EQ(later.size + s->padding_for(later, Direction::to_peer), 128u);
  EXPECT_EQ(s->counters().handshake_packets, 4u);
}

TEST(Shaping, AcksDoNotConsumeHandshakeBudget) {
  auto s = make_shaping_reality(fixed());
  (void)s->padding_for(tcp(40000, 443, 517, true), Direction::to_peer);
  const auto ack = tcp(40000, 443, 0, false, 0x10);
  EXPECT_EQ(ack.size + s->padding_for(ack, Direction::to_peer), 64u);
  const auto m = tcp(40000, 443, 60);
  EXPECT_EQ(m.size + s->padding_for(m, Direction::to_peer), 1000u);
}

TEST(Shaping, ObservedHelloShapesReplies) {
  auto s = make_shaping_reality(fixed());
  s->observe(tcp(40000, 443, 517, true), Direction::from_peer);
  const auto reply = tcp(443, 40000, 90);
  EXPECT_EQ(reply.size + s->padding_for(reply, Direction::to_peer), 1000u);
  const auto other = tcp(443, 40001, 90);
  EXPECT_EQ(other.size + s->padding_for(other, Direction::to_peer), 192u);
}

TEST(Shaping, ResetEndsFlow) {
  auto s = make_shaping_reality(fixed());
  (void)s->padding_for(tcp(40000, 443, 517, true), Direction::to_peer);
  (void)s->padding_for(tcp(443, 40000, 0, false, 0x04), Direction::to_peer);
  const auto m = tcp(40000, 443, 60);
  EXPECT_EQ(m.size + s->padding_for(m, Direction::to_peer), 128u);
}

TEST(Shaping, BudgetCapsPadding) {
  auto p = fixed();
  p.burst_bytes = 4096;
  p.budget_percent = 10;
  auto s = make_shaping_reality(p);
  for (std::uint16_t port = 1000; port < 1200; ++port) {
    (void)s->padding_for(tcp(port, 443, 200, true), Direction::to_peer);
  }
  const auto c = s->counters();
  EXPECT_GT(c.skipped, 0u);
  EXPECT_LE(c.padding, 4096 + c.bytes / 10);
}

TEST(Shaping, LargeTransferLeavesPaddingForNewConnections) {
  auto p = fixed();
  p.burst_bytes = 65536;
  p.handshake_reserve = 49152;
  p.budget_percent = 15;
  auto s = make_shaping_reality(p);
  // A large download: nothing but small acknowledgements goes out, for long enough to use the budget up.
  const auto ack = tcp(40000, 443, 0, false, 0x10);
  for (int i = 0; i < 200000; ++i) {
    (void)s->padding_for(ack, Direction::to_peer);
  }
  EXPECT_GT(s->counters().skipped, 0u);
  // A new connection still gets the padding for its first packets.
  const auto hello = tcp(41000, 443, 517, true);
  EXPECT_EQ(hello.size + s->padding_for(hello, Direction::to_peer), 1000u);
  const auto c = s->counters();
  EXPECT_LE(c.padding, 65536 + c.bytes * 15 / 100);
}

TEST(Shaping, FlowTableIsBounded) {
  auto p = fixed();
  p.max_flows = 8;
  auto s = make_shaping_reality(p);
  for (std::uint16_t port = 1000; port < 1100; ++port) {
    s->observe(tcp(port, 443, 300, true), Direction::from_peer);
  }
  const auto m = tcp(443, 1099, 10);
  EXPECT_EQ(m.size + s->padding_for(m, Direction::to_peer), 1000u);
}

TEST(Shaping, ParamsDependOnSeedAndStayInRange) {
  const std::array<std::uint8_t, 4> a{1, 2, 3, 4};
  const auto pa = shaping_params(a);
  const auto pa2 = shaping_params(a);
  EXPECT_EQ(pa.quantum, pa2.quantum);
  EXPECT_EQ(pa.handshake_floor, pa2.handshake_floor);
  bool differs = false;
  for (std::uint8_t i = 0; i < 16 && !differs; ++i) {
    const std::array<std::uint8_t, 1> seed{i};
    const auto q = shaping_params(seed);
    differs = q.quantum != pa.quantum || q.handshake_floor != pa.handshake_floor;
    EXPECT_GE(q.handshake_floor, 1000u);
    EXPECT_LE(q.handshake_floor, 1200u);
    EXPECT_GE(q.handshake_packets, 8u);
    EXPECT_LE(q.handshake_packets, 16u);
    EXPECT_GE(q.budget_percent, 15u);
    EXPECT_LE(q.budget_percent, 30u);
  }
  EXPECT_TRUE(differs);
}

TEST(Shaping, JitterStaysWithinBounds) {
  auto p = fixed();
  p.handshake_jitter = 40;
  p.handshake_packets = 1;
  auto s = make_shaping_reality(p);
  for (std::uint16_t port = 2000; port < 2100; ++port) {
    const auto m = tcp(port, 443, 300, true);
    const auto total = m.size + s->padding_for(m, Direction::to_peer);
    EXPECT_GE(total, 1000u);
    EXPECT_LE(total, 1040u);
  }
}

TEST(Shaping, MidSizeBatchesPaddedToFloor) {
  auto p = fixed();
  p.small_batch = 200;
  auto s = make_shaping_reality(p);
  EXPECT_EQ(s->batch_padding(150), 0u);
  EXPECT_EQ(s->batch_padding(200), 0u);
  EXPECT_EQ(s->batch_padding(330), 670u);
  EXPECT_EQ(s->batch_padding(1000), 0u);
  EXPECT_EQ(s->batch_padding(5000), 0u);
  EXPECT_EQ(s->counters().batches, 1u);
}

TEST(Shaping, BatchPaddingRespectsBudget) {
  auto p = fixed();
  p.burst_bytes = 2000;
  p.budget_percent = 0;
  auto s = make_shaping_reality(p);
  EXPECT_GT(s->batch_padding(300), 0u);
  EXPECT_GT(s->batch_padding(300), 0u);
  EXPECT_EQ(s->batch_padding(300), 0u);
}

TEST(Shaping, StreamHandshakeWritesReachTheFloor) {
  auto s = make_shaping_reality(fixed());
  EXPECT_EQ(s->stream_padding(0, 300), 700u);
  EXPECT_EQ(s->stream_padding(3, 517), 483u);
  // Past the handshake writes: rounded to the quantum.
  EXPECT_EQ(s->stream_padding(4, 300), 20u);
  EXPECT_EQ(s->stream_padding(5, 640), 0u);
  // A handshake write already above the floor is only rounded.
  EXPECT_EQ(s->stream_padding(0, 1500), 36u);
  // Bulk writes are left alone.
  EXPECT_EQ(s->stream_padding(9, 16384 + 3), 0u);
  EXPECT_EQ(s->counters().handshake_packets, 2u);
}

TEST(Shaping, StreamPaddingKeepsTheBudget) {
  auto p = fixed();
  p.burst_bytes = 4096;
  p.budget_percent = 10;
  auto s = make_shaping_reality(p);
  for (int i = 0; i < 500; ++i) {
    (void)s->stream_padding(0, 100);
  }
  const auto c = s->counters();
  EXPECT_GT(c.skipped, 0u);
  EXPECT_LE(c.padding, 4096 + c.bytes / 10);
}

TEST(Shaping, OffPadsNoStreams) { EXPECT_EQ(make_shaping_off()->stream_padding(0, 100), 0u); }
