#pragma once

#include <chrono>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "core/base/net.hpp"

namespace roommate::server {

// Placeholder addresses for real ones. Each real address has a number; its placeholder is the address with that number
// in the range of its kind.
class FakePool {
public:
  using Time = std::chrono::milliseconds;

  struct Hit {
    core::Ip real;
    const std::string* service = nullptr;
  };

  // An IPv6 address gets a placeholder in `range6`; without one it gets none.
  explicit FakePool(core::Ipv4Prefix range, std::optional<core::Ipv6Prefix> range6 = std::nullopt);

  std::optional<core::Ip> map(const core::Ip& real, std::string_view service, Time now);
  std::optional<Hit> real_for(const core::Ip& fake, Time now);
  std::optional<core::Ip> fake_for(const core::Ip& real, Time now);
  std::size_t expire(Time idle_before);
  std::size_t size() const noexcept { return by_number_.size(); }
  std::size_t capacity() const noexcept { return capacity_; }

private:
  struct Entry {
    core::Ip real;
    std::string service;
    Time used{};
    std::list<std::uint32_t>::iterator pos;
  };

  void touch(Entry& e, Time now);
  void drop(std::uint32_t number);
  core::Ip fake(std::uint32_t number, const core::Ip& real) const noexcept;
  // Nothing for an address outside the ranges.
  std::optional<std::uint32_t> number(const core::Ip& fake) const noexcept;

  core::Ipv4Prefix range_;
  std::optional<core::Ipv6Prefix> range6_;
  std::size_t capacity_ = 0;
  std::size_t next_ = 0;
  std::unordered_map<std::uint32_t, Entry> by_number_;
  std::map<core::Ip, std::uint32_t> by_real_;
  std::list<std::uint32_t> lru_;
};

}
