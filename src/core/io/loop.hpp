#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <uv.h>

#include "core/base/errc.hpp"

namespace roommate::core {

class Loop {
public:
  using Task = std::function<void()>;

  static Result<std::unique_ptr<Loop>> create();

  ~Loop();
  Loop(const Loop&) = delete;
  Loop& operator=(const Loop&) = delete;

  uv_loop_t* native() noexcept { return &loop_; }

  void run();
  bool run_once();
  void post(Task task);
  void stop();
  bool in_loop_thread() const noexcept;
  std::chrono::milliseconds now() const noexcept;

private:
  Loop() = default;
  static void on_async(uv_async_t* handle);
  void drain();

  uv_loop_t loop_{};
  uv_async_t* async_ = nullptr;
  std::mutex mutex_;
  std::vector<Task> pending_;
  uv_thread_t thread_{};
  bool thread_known_ = false;
};

class Timer {
public:
  using Callback = std::function<void()>;

  explicit Timer(Loop& loop);
  ~Timer();
  Timer(const Timer&) = delete;
  Timer& operator=(const Timer&) = delete;

  void start(std::chrono::milliseconds timeout, std::chrono::milliseconds repeat, Callback cb);
  void start(std::chrono::milliseconds timeout, Callback cb) {
    start(timeout, std::chrono::milliseconds{0}, std::move(cb));
  }
  void stop();
  bool active() const noexcept;

private:
  struct State;
  State* state_;
};

}
