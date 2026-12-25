#include "core/io/loop.hpp"

#include <utility>

namespace roommate::core {

Result<std::unique_ptr<Loop>> Loop::create() {
  std::unique_ptr<Loop> loop(new Loop());
  if (uv_loop_init(&loop->loop_) != 0) {
    return fail(Errc::loop_init);
  }
  loop->async_ = new uv_async_t{};
  if (uv_async_init(&loop->loop_, loop->async_, &Loop::on_async) != 0) {
    delete loop->async_;
    loop->async_ = nullptr;
    uv_loop_close(&loop->loop_);
    return fail(Errc::async_init);
  }
  loop->async_->data = loop.get();
  uv_unref(reinterpret_cast<uv_handle_t*>(loop->async_));
  return loop;
}

Loop::~Loop() {
  if (async_ == nullptr) {
    return;
  }
  drain();
  uv_walk(
      &loop_,
      [](uv_handle_t* h, void*) {
        if (!uv_is_closing(h)) {
          uv_close(h, nullptr);
        }
      },
      nullptr);
  while (uv_run(&loop_, UV_RUN_NOWAIT) != 0) {
  }
  uv_loop_close(&loop_);
  delete async_;
}

void Loop::run() {
  thread_ = uv_thread_self();
  thread_known_ = true;
  uv_ref(reinterpret_cast<uv_handle_t*>(async_));
  uv_run(&loop_, UV_RUN_DEFAULT);
  uv_unref(reinterpret_cast<uv_handle_t*>(async_));
  drain();
}

bool Loop::run_once() {
  thread_ = uv_thread_self();
  thread_known_ = true;
  return uv_run(&loop_, UV_RUN_ONCE) != 0;
}

void Loop::post(Task task) {
  {
    std::lock_guard lock(mutex_);
    pending_.push_back(std::move(task));
  }
  uv_async_send(async_);
}

void Loop::stop() {
  post([this] { uv_stop(&loop_); });
}

bool Loop::in_loop_thread() const noexcept {
  if (!thread_known_) {
    return true;
  }
  uv_thread_t self = uv_thread_self();
  return uv_thread_equal(&self, &thread_) != 0;
}

std::chrono::milliseconds Loop::now() const noexcept {
  return std::chrono::milliseconds{uv_now(&loop_)};
}

void Loop::on_async(uv_async_t* handle) {
  static_cast<Loop*>(handle->data)->drain();
}

void Loop::drain() {
  std::vector<Task> tasks;
  {
    std::lock_guard lock(mutex_);
    tasks.swap(pending_);
  }
  for (auto& t : tasks) {
    t();
  }
}

struct Timer::State {
  uv_timer_t handle{};
  Callback cb;
  bool owner_alive = true;
};

Timer::Timer(Loop& loop) : state_(new State()) {
  uv_timer_init(loop.native(), &state_->handle);
  state_->handle.data = state_;
}

Timer::~Timer() {
  state_->owner_alive = false;
  state_->cb = nullptr;
  uv_timer_stop(&state_->handle);
  uv_close(reinterpret_cast<uv_handle_t*>(&state_->handle),
           [](uv_handle_t* h) { delete static_cast<State*>(h->data); });
}

void Timer::start(std::chrono::milliseconds timeout, std::chrono::milliseconds repeat, Callback cb) {
  state_->cb = std::move(cb);
  uv_timer_start(
      &state_->handle,
      [](uv_timer_t* h) {
        auto* s = static_cast<State*>(h->data);
        if (s->owner_alive && s->cb) {
          auto cb = s->cb;
          cb();
        }
      },
      static_cast<std::uint64_t>(timeout.count()), static_cast<std::uint64_t>(repeat.count()));
}

void Timer::stop() { uv_timer_stop(&state_->handle); }

bool Timer::active() const noexcept {
  return uv_is_active(reinterpret_cast<const uv_handle_t*>(&state_->handle)) != 0;
}

}
