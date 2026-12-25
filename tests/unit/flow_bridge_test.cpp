#include <gtest/gtest.h>

#include <thread>

#include "client/streams/flow_bridge.hpp"

using namespace roommate;
using client::FlowBridge;
using client::PacketFlow;

namespace {

struct FakeFlow : PacketFlow {
  Inbound inbound;
  std::vector<std::vector<std::vector<std::uint8_t>>> written;
  bool fail_start = false;
  int stops = 0;

  core::Status start(unsigned, Inbound in) override {
    if (fail_start) {
      return core::fail(core::Errc::io);
    }
    inbound = std::move(in);
    return {};
  }
  void write(Packets packets) override {
    auto& b = written.emplace_back();
    for (const auto& p : packets) {
      b.emplace_back(p.begin(), p.end());
    }
  }
  void stop() override { ++stops; }
  std::string name() const override { return "flow0"; }
};

std::vector<std::uint8_t> packet(std::uint8_t tag, std::size_t n = 20) { return std::vector<std::uint8_t>(n, tag); }

void push(const PacketFlow::Inbound& in, const std::vector<std::vector<std::uint8_t>>& packets) {
  std::vector<std::span<const std::uint8_t>> spans(packets.begin(), packets.end());
  in(spans);
}

struct Fixture {
  std::unique_ptr<core::Loop> loop = *core::Loop::create();
  std::shared_ptr<FakeFlow> flow = std::make_shared<FakeFlow>();
  std::vector<std::vector<std::uint8_t>> got;
  std::vector<std::thread::id> threads;
  std::shared_ptr<FlowBridge> bridge = FlowBridge::create(*loop, flow, [this](std::span<const std::uint8_t> p) {
    got.emplace_back(p.begin(), p.end());
    threads.push_back(std::this_thread::get_id());
  });

  // The loop's wake-up handle does not keep it running on its own, so a timer does.
  void run_until(const std::function<bool()>& done) {
    core::Timer tick(*loop);
    tick.start(std::chrono::milliseconds(5), std::chrono::milliseconds(5), [] {});
    for (int i = 0; i < 100 && !done(); ++i) {
      loop->run_once();
    }
  }
};

}

TEST(FlowBridge, PacketsFromAnotherThreadArriveInOrderOnTheLoop) {
  Fixture f;
  ASSERT_TRUE(f.bridge->start(1280));
  std::thread platform([&] {
    push(f.flow->inbound, {packet(1), packet(2)});
    push(f.flow->inbound, {packet(3)});
  });
  platform.join();
  f.run_until([&] { return f.got.size() == 3; });
  ASSERT_EQ(f.got.size(), 3u);
  EXPECT_EQ(f.got[0], packet(1));
  EXPECT_EQ(f.got[2], packet(3));
  for (auto id : f.threads) {
    EXPECT_EQ(id, std::this_thread::get_id());
  }
}

TEST(FlowBridge, WritesLeaveInOneBatch) {
  Fixture f;
  ASSERT_TRUE(f.bridge->start(1280));
  f.bridge->send(packet(1));
  f.bridge->send(packet(2));
  f.bridge->send(packet(3));
  EXPECT_TRUE(f.flow->written.empty());
  f.run_until([&] { return !f.flow->written.empty(); });
  ASSERT_EQ(f.flow->written.size(), 1u);
  EXPECT_EQ(f.flow->written[0].size(), 3u);
  EXPECT_EQ(f.flow->written[0][1], packet(2));
}

TEST(FlowBridge, InboundQueueIsBounded) {
  Fixture f;
  ASSERT_TRUE(f.bridge->start(1280));
  const std::size_t n = FlowBridge::inbound_limit / 60000 + 5;
  std::vector<std::vector<std::uint8_t>> big(n, packet(7, 60000));
  push(f.flow->inbound, big);
  push(f.flow->inbound, {packet(1, 0), packet(1, FlowBridge::max_packet + 1)});
  EXPECT_EQ(f.bridge->dropped(), 5u + 2u);
  f.run_until([&] { return f.got.size() == n - 5; });
  EXPECT_EQ(f.got.size(), n - 5);
}

TEST(FlowBridge, CloseFlushesWritesAndStopsTheFlow) {
  Fixture f;
  ASSERT_TRUE(f.bridge->start(1280));
  f.bridge->send(packet(1));
  f.bridge->close();
  ASSERT_EQ(f.flow->written.size(), 1u);
  EXPECT_EQ(f.flow->stops, 1);
  f.bridge->send(packet(2));
  f.bridge->close();
  EXPECT_EQ(f.flow->written.size(), 1u);
  EXPECT_EQ(f.flow->stops, 1);
}

TEST(FlowBridge, PacketsAfterCloseAreIgnored) {
  Fixture f;
  ASSERT_TRUE(f.bridge->start(1280));
  push(f.flow->inbound, {packet(1)});
  f.bridge->close();
  push(f.flow->inbound, {packet(2)});
  f.bridge.reset();
  push(f.flow->inbound, {packet(3)});
  f.run_until([] { return false; });
  EXPECT_TRUE(f.got.empty());
}

TEST(FlowBridge, ClosingWhileDeliveringIsSafe) {
  Fixture f;
  std::shared_ptr<FlowBridge> bridge;
  bridge = FlowBridge::create(*f.loop, f.flow, [&](std::span<const std::uint8_t> p) {
    f.got.emplace_back(p.begin(), p.end());
    bridge->close();
  });
  ASSERT_TRUE(bridge->start(1280));
  push(f.flow->inbound, {packet(1), packet(2)});
  f.run_until([&] { return !f.got.empty(); });
  EXPECT_EQ(f.got.size(), 1u);
}

TEST(FlowBridge, StartFailureIsReported) {
  Fixture f;
  f.flow->fail_start = true;
  EXPECT_FALSE(f.bridge->start(1280));
}
