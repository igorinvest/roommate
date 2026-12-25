#include <gtest/gtest.h>

#include <chrono>
#include <vector>

#include "core/io/stream_window.hpp"

using namespace roommate::core;

namespace {

using namespace std::chrono_literals;

constexpr ReceiveLimits limits{};
const ReceiveWindow::Time start{};

std::size_t nobody() { return 0; }

// The sender fills the window and the receiver takes everything, `rounds` times.
void run(ReceiveWindow& w, int rounds, std::size_t others) {
  for (int i = 0; i < rounds; ++i) {
    w.received(w.size(), start);
    while (w.unread() > 0) {
      (void)w.taken(16384, start, limits, [&] { return others; });
    }
  }
}

}

// Streams that grow and then stop, one after another: together they never hold more than the total.
TEST(StreamWindow, StoppedStreamsStayWithinTheTotal) {
  std::vector<ReceiveWindow> all;
  std::size_t held = 0;
  for (int i = 0; i < 60; ++i) {
    auto& w = all.emplace_back(limits.least, start);
    (void)w.open(limits, held);
    run(w, 20, held);
    w.received(w.size(), start);
    held += w.held(start);
  }
  EXPECT_LE(held, limits.total + 60 * limits.least);
  EXPECT_GE(all.back().size(), limits.least);
}

TEST(StreamWindow, OneFastStreamGetsALargeWindow) {
  ReceiveWindow w(limits.least, start);
  run(w, 20, 0);
  EXPECT_GE(w.size(), 4u << 20);
}

TEST(StreamWindow, ASlowReceiverDoesNotGrow) {
  ReceiveWindow w(limits.least, start);
  w.received(w.size(), start);
  for (int i = 0; i < 1000; ++i) {
    const auto now = start + i * 100ms;
    w.received(w.taken(1000, now, limits, nobody), now);
  }
  EXPECT_EQ(w.size(), limits.least);
}

TEST(StreamWindow, ShrinksWhenOthersNeedTheMemory) {
  ReceiveWindow w(limits.least, start);
  run(w, 20, 0);
  run(w, 200, limits.total);
  EXPECT_EQ(w.size(), limits.least);
}

TEST(StreamWindow, AnIdleStreamIsNotCounted) {
  ReceiveWindow w(limits.least, start);
  run(w, 1, 0);
  EXPECT_EQ(w.held(start + 2s), 0u);
  w.received(1, start);
  EXPECT_EQ(w.held(start + 2s), w.size());
}

TEST(StreamWindow, TakingMoreThanArrivedGivesNothingExtra) {
  ReceiveWindow w(limits.least, start);
  w.received(100, start);
  EXPECT_EQ(w.taken(5000, start, limits, nobody), 100u);
  EXPECT_EQ(w.taken(5000, start, limits, nobody), 0u);
}

TEST(ConnectionWindow, KeepsBackOnlyWhatIsTooMuch) {
  ConnectionWindow c;
  EXPECT_EQ(c.received(900, 1000), 900u);
  EXPECT_EQ(c.received(200, 1000), 100u);
  // Bytes that come and are taken pass through as before.
  EXPECT_EQ(c.received(500, 1000), 0u);
  EXPECT_EQ(c.taken(500, 1000), 500u);
  EXPECT_EQ(c.taken(1100, 1000), 100u);
}
