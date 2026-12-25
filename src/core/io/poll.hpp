#pragma once

#include <functional>
#include <memory>

#include "core/base/errc.hpp"
#include "core/io/loop.hpp"

namespace roommate::core {

class Poll {
public:
  using Callback = std::function<void(int status)>;

  static Result<std::unique_ptr<Poll>> readable(Loop& loop, int fd, Callback cb);
  ~Poll();
  Poll(const Poll&) = delete;
  Poll& operator=(const Poll&) = delete;

  void stop();

  struct State;

private:
  Poll() = default;
  State* state_ = nullptr;
};

}
