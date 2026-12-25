#include <atomic>
#include <thread>

#include <gtest/gtest.h>

#include "core/io/loop.hpp"

using namespace std::chrono_literals;
using roommate::core::Loop;
using roommate::core::Timer;

TEST(Loop, TimerDestroyedBeforeFiringNeverCalls) {
  auto loop = std::move(Loop::create()).value();
  bool fired = false;
  {
    Timer timer(*loop);
    timer.start(1ms, [&] { fired = true; });
  }
  Timer guard(*loop);
  guard.start(20ms, [&] { loop->stop(); });
  loop->run();
  EXPECT_FALSE(fired);
}

TEST(Loop, TimerCanDestroyItselfInCallback) {
  auto loop = std::move(Loop::create()).value();
  auto timer = std::make_unique<Timer>(*loop);
  timer->start(1ms, [&] {
    timer.reset();
    loop->stop();
  });
  loop->run();
  EXPECT_EQ(timer, nullptr);
}

TEST(Loop, PendingTasksRunOnDestruction) {
  bool ran = false;
  {
    auto loop = std::move(Loop::create()).value();
    loop->post([&] { ran = true; });
  }
  EXPECT_TRUE(ran);
}
