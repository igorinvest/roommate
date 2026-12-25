#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

#include "core/io/loop.hpp"
#include "core/wire/proto.hpp"

namespace roommate::client {

// Asks the server for a sign of life now and then, at uneven times, and tells when it stays silent.
class Keepalive {
public:
  struct Hooks {
    std::function<void(core::proto::Ping)> send;
    std::function<void()> lost;
  };

  Keepalive(core::Loop& loop, std::chrono::seconds min, std::chrono::seconds max, Hooks hooks)
      : timer_(loop), min_(min), max_(max), hooks_(std::move(hooks)) {}

  void start();
  void stop() { timer_.stop(); }
  void on_pong() { unanswered_ = 0; }
  // Asks at once and gives the server a few seconds.
  void check_now();

private:
  void ask_after(std::chrono::seconds wait);
  void ask();
  std::chrono::seconds uneven_wait() const;

  core::Timer timer_;
  std::chrono::seconds min_;
  std::chrono::seconds max_;
  Hooks hooks_;
  unsigned unanswered_ = 0;
  std::uint64_t last_id_ = 0;
};

}
