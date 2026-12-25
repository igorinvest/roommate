#include "core/io/poll.hpp"

namespace roommate::core {

struct Poll::State {
  uv_poll_t handle{};
  Callback cb;
};

Result<std::unique_ptr<Poll>> Poll::readable(Loop& loop, int fd, Callback cb) {
  auto* st = new State();
  st->handle.data = st;
  st->cb = std::move(cb);
  if (uv_poll_init(loop.native(), &st->handle, fd) != 0) {
    delete st;
    return fail(Errc::poll_init);
  }
  std::unique_ptr<Poll> p(new Poll());
  p->state_ = st;
  if (uv_poll_start(&st->handle, UV_READABLE, [](uv_poll_t* h, int status, int) {
        auto* s = static_cast<State*>(h->data);
        if (s->cb) {
          auto cb = s->cb;
          cb(status);
        }
      }) != 0) {
    return fail(Errc::poll_init);
  }
  return p;
}

Poll::~Poll() { stop(); }

void Poll::stop() {
  if (state_ == nullptr) {
    return;
  }
  state_->cb = nullptr;
  uv_poll_stop(&state_->handle);
  uv_close(reinterpret_cast<uv_handle_t*>(&state_->handle),
           [](uv_handle_t* h) { delete static_cast<State*>(h->data); });
  state_ = nullptr;
}

}
