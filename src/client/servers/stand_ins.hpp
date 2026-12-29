#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>

#include "core/base/net.hpp"

namespace roommate::client {

// The addresses the device gets for listed names while it uses several servers. Every server answers with addresses of
// its own choice, and two may choose the same one for different sites. So the device gets one from here, and this
// remembers which address on which server it stands for.
class StandIns {
public:
  using Time = std::chrono::milliseconds;
  struct There {
    std::size_t server = 0;
    core::Ipv4 address;
    friend auto operator<=>(const There&, const There&) = default;
  };

  // `capacity`: at most this many at a time; the one that was not used for longest makes room.
  StandIns(core::Ipv4Prefix range, std::size_t capacity);

  // The same one again for the same address on the same server.
  core::Ipv4 give(const There& there, Time now);
  std::optional<There> find(core::Ipv4 here, Time now);
  std::optional<core::Ipv4> find(const There& there, Time now);
  void expire(Time idle_before);
  std::size_t size() const noexcept { return by_here_.size(); }

private:
  struct Entry {
    There there;
    Time used{};
    std::list<std::uint32_t>::iterator pos;
  };
  void touch(Entry& e, Time now);
  void drop(std::uint32_t here);

  core::Ipv4Prefix range_;
  std::size_t capacity_;
  std::uint32_t next_ = 0;
  std::unordered_map<std::uint32_t, Entry> by_here_;
  std::map<There, std::uint32_t> by_there_;
  // The last used first.
  std::list<std::uint32_t> recent_;
};

}
