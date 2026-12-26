#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "client/streams/stream_stack.hpp"
#include "core/wire/packet.hpp"
#include "ipv6_packet.hpp"

using namespace roommate::core;
using roommate::client::StreamStack;
namespace test = roommate::test;

namespace {

constexpr const char* app = "fd72:6f6f:6d6d:6174::a42:2";
constexpr const char* site = "2600::1";

class Carrier : public StreamCarrier {
public:
  std::vector<std::string> asked;

  void set_handlers(StreamHandlers) override {}
  Result<StreamId> open(std::string_view authority) override {
    asked.emplace_back(authority);
    return static_cast<StreamId>(asked.size());
  }
  void accept(StreamId) override {}
  void refuse(StreamId, int) override {}
  bool write(StreamId, std::span<const std::uint8_t>) override { return true; }
  void finish(StreamId) override {}
  void reset(StreamId) override {}
  void consumed(StreamId, std::size_t) override {}
};

struct Rig {
  std::unique_ptr<Loop> loop = *Loop::create();
  std::vector<std::vector<std::uint8_t>> out;
  Carrier carrier;
  std::unique_ptr<StreamStack> stack = *StreamStack::create(
      *loop, [this](std::span<const std::uint8_t> p) { out.emplace_back(p.begin(), p.end()); }, 1280);

  Rig() { stack->set_carrier(&carrier); }
  void settle() {
    Timer t(*loop);
    t.start(std::chrono::milliseconds(50), [this] { loop->stop(); });
    loop->run();
  }
};

}

TEST(StreamStack6, AnAppHearsConnectedOnlyWhenTheServerIs) {
  Rig rig;
  ASSERT_TRUE(rig.stack->input(test::tcp6(app, site, 443, 0x02, 100)));
  ASSERT_EQ(rig.carrier.asked, std::vector<std::string>{"[2600::1]:443"});
  rig.settle();
  EXPECT_TRUE(rig.out.empty());
  rig.stack->on_response(&rig.carrier, 1, 200);
  rig.settle();
  ASSERT_EQ(rig.out.size(), 1u);
  const auto& answer = rig.out[0];
  EXPECT_EQ(answer[53] & 0x17, 0x12);
  EXPECT_EQ(test::sum6(answer, packet::proto_tcp), 0xffff);
  EXPECT_EQ(packet::src(answer)->str(), site);
  EXPECT_EQ(packet::dst(answer)->str(), app);
}

TEST(StreamStack6, ARefusedSiteIsAReset) {
  Rig rig;
  ASSERT_TRUE(rig.stack->input(test::tcp6(app, site, 443, 0x02, 100)));
  rig.stack->on_response(&rig.carrier, 1, 403);
  rig.settle();
  ASSERT_EQ(rig.out.size(), 1u);
  EXPECT_EQ(rig.out[0][53], 0x14);
  EXPECT_EQ(rig.stack->flows(), 0u);
}

TEST(StreamStack6, OnlyWholeTcpPacketsOpenAnything) {
  Rig rig;
  std::vector<std::uint8_t> ping(16, 0);
  ping[0] = 128;
  auto echo = test::packet6(app, site, packet::proto_icmp6, ping);
  test::put_check6(echo, packet::proto_icmp6, 42);
  EXPECT_FALSE(rig.stack->input(echo));
  EXPECT_FALSE(rig.stack->input(test::udp6(app, site, 443)));
  EXPECT_FALSE(rig.stack->input(test::tcp6(app, site, 443, 0x10, 5, 6))) << "a connection that is not ours";
  auto syn = test::tcp6(app, site, 443, 0x02);
  std::vector<std::uint8_t> behind(syn.begin() + 40, syn.end());
  behind.insert(behind.begin(), {packet::proto_tcp, 0, 0, 0, 0, 0, 0, 0});
  EXPECT_FALSE(rig.stack->input(test::packet6(app, site, 60, behind)));
  rig.stack->input(test::packet6(app, site, 44, behind));
  for (std::size_t n = 0; n < syn.size(); ++n) {
    rig.stack->input(std::span(syn).first(n));
  }
  rig.settle();
  EXPECT_TRUE(rig.out.empty());
  EXPECT_TRUE(rig.carrier.asked.empty());
}
