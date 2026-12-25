#include "client/connection/keepalive.hpp"

#include <string>

#include "core/base/crypto.hpp"

namespace roommate::client {

namespace {

// The connection is lost when this many questions in a row had no answer and the next is due.
constexpr unsigned max_unanswered = 2;
constexpr std::chrono::seconds check_now_wait{5};
constexpr std::uint64_t max_padding = 64;

}

void Keepalive::start() {
  unanswered_ = 0;
  ask_after(uneven_wait());
}

void Keepalive::check_now() {
  unanswered_ = max_unanswered;
  ask();
  ask_after(check_now_wait);
}

void Keepalive::ask_after(std::chrono::seconds wait) {
  timer_.start(wait, [this] {
    if (++unanswered_ > max_unanswered) {
      hooks_.lost();
      return;
    }
    ask();
    ask_after(uneven_wait());
  });
}

void Keepalive::ask() {
  const auto padding = static_cast<std::size_t>(core::crypto::random_u64() % max_padding);
  hooks_.send(core::proto::Ping{++last_id_, std::string(padding, 'x')});
}

std::chrono::seconds Keepalive::uneven_wait() const {
  if (max_ <= min_) {
    return min_;
  }
  const auto span = static_cast<std::uint64_t>((max_ - min_).count());
  return min_ + std::chrono::seconds{core::crypto::random_u64() % (span + 1)};
}

}
