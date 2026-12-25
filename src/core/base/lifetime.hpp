#pragma once

#include <memory>
#include <utility>

namespace roommate::core {

// A member of an object that calls code which may destroy it, or that starts work which may finish after
// it. Take a watch before the call, and use the object afterwards only while the watch is true:
//
//   const auto alive = lifetime_.watch();
//   callback();
//   if (!alive) { return; }
class Lifetime {
public:
  class Watch {
  public:
    Watch() = default;
    explicit operator bool() const noexcept { return alive_ && *alive_; }

  private:
    friend class Lifetime;
    explicit Watch(std::shared_ptr<const bool> alive) : alive_(std::move(alive)) {}
    std::shared_ptr<const bool> alive_;
  };

  Lifetime() = default;
  ~Lifetime() { end(); }
  Lifetime(const Lifetime&) = delete;
  Lifetime& operator=(const Lifetime&) = delete;

  Watch watch() const { return Watch(alive_); }
  // For an owner that is of no more use before its members are destroyed.
  void end() noexcept { *alive_ = false; }

private:
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}
