#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <utility>

namespace roommate::core {

// Shares one amount of memory between streams that come and go: a stream may take half of what the
// others leave free. However many of them stand still, the next one still gets something.
constexpr std::size_t fair_share(std::size_t total, std::size_t others, std::size_t least, std::size_t most) {
  return std::clamp((total > others ? total - others : 0) / 2, least, most);
}

// The memory one connection may use for received bytes that the apps have not taken yet.
struct ReceiveLimits {
  std::size_t total = 12u << 20;
  std::size_t least = 64u << 10;  // every stream has at least this window, however many there are
  std::size_t first = 1u << 20;   // a new one gets up to this at once
  std::size_t most = 8u << 20;
};

// How much one TCP stream may be sent before its receiver takes the bytes. It grows while the receiver
// takes them fast, so a fast download over a long path is not held back, and stays small for the others.
class ReceiveWindow {
public:
  using Time = std::chrono::steady_clock::time_point;

  ReceiveWindow(std::size_t least, Time now) : size_(least), last_(now), since_when_(now) {}

  // The stream opens with the least. Returns how many more bytes the sender may send right away.
  std::size_t open(const ReceiveLimits& limits, std::size_t others) {
    const std::size_t before = std::exchange(size_, fair_share(limits.total, others, limits.least, limits.first));
    return size_ - before;
  }

  void received(std::size_t n, Time now) {
    unread_ += n;
    last_ = now;
  }

  // The receiver took n bytes. Returns how many more the sender may now send. others() is what the
  // connection's other streams hold.
  template <typename Others>
  std::size_t taken(std::size_t n, Time now, const ReceiveLimits& limits, Others&& others) {
    n = std::min(n, unread_);
    unread_ -= n;
    since_ += n;
    if (since_ < size_ / 2) {
      return n;
    }
    const bool fast = now - since_when_ < std::chrono::seconds(1);
    since_ = 0;
    since_when_ = now;
    const std::size_t share = fair_share(limits.total, others(), limits.least, limits.most);
    if (size_ > share) {
      // What the sender was already allowed can't be taken back, only not renewed.
      const std::size_t less = std::min(size_ - share, n);
      size_ -= less;
      return n - less;
    }
    const std::size_t more = fast ? std::min(size_, share - size_) : 0;
    size_ += more;
    return n + more;
  }

  // What to count for this stream: its whole window while it is in use, nothing while it is idle.
  std::size_t held(Time now) const { return unread_ > 0 || now - last_ < std::chrono::seconds(1) ? size_ : 0; }
  std::size_t unread() const noexcept { return unread_; }
  std::size_t size() const noexcept { return size_; }

private:
  std::size_t size_;
  std::size_t unread_ = 0;
  Time last_;  // when bytes last arrived
  // Taken since the size was last looked at, and when that was.
  std::size_t since_ = 0;
  Time since_when_;
};

// The connection's own window. Bytes are given back as they arrive, so streams that stand still don't
// stop the others. What waits beyond the limit is kept back, which bounds the memory.
class ConnectionWindow {
public:
  // Both return how many bytes to give back to the connection now.
  std::size_t received(std::size_t n, std::size_t limit) {
    unread_ += n;
    owed_ += n;
    return settle(limit);
  }
  std::size_t taken(std::size_t n, std::size_t limit) {
    unread_ -= std::min(n, unread_);
    return settle(limit);
  }

private:
  std::size_t settle(std::size_t limit) {
    const std::size_t keep = unread_ > limit ? unread_ - limit : 0;
    const std::size_t back = owed_ > keep ? owed_ - keep : 0;
    owed_ -= back;
    return back;
  }

  std::size_t unread_ = 0;
  std::size_t owed_ = 0;
};

}
