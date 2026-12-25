#include <atomic>
#include <thread>

#include <gtest/gtest.h>

#include "core/io/loop.hpp"

using namespace std::chrono_literals;
using roommate::core::Loop;
using roommate::core::Timer;

TEST(Loop, CreatesAndDestroys) {
  auto loop = Loop::create();
  ASSERT_TRUE(loop.has_value());
}

TEST(Loop, PostFromOtherThreadRunsOnLoop) {
  auto loop = std::move(Loop::create()).value();
  std::atomic<bool> ran{false};
  std::atomic<bool> on_loop{false};
  std::thread t([&] {
    loop->post([&] {
      ran = true;
      on_loop = loop->in_loop_thread();
      loop->stop();
    });
  });
  loop->run();
  t.join();
  EXPECT_TRUE(ran);
  EXPECT_TRUE(on_loop);
}

TEST(Loop, TimerFiresAndRepeats) {
  auto loop = std::move(Loop::create()).value();
  Timer timer(*loop);
  int fired = 0;
  timer.start(1ms, 1ms, [&] {
    if (++fired == 3) {
      timer.stop();
      loop->stop();
    }
  });
  loop->run();
  EXPECT_EQ(fired, 3);
  EXPECT_FALSE(timer.active());
}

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
