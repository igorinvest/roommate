#pragma once

#include <chrono>
#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "core/base/net.hpp"

namespace roommate::server {

class FakePool {
public:
  using Time = std::chrono::milliseconds;

  struct Hit {
    core::Ipv4 real;
    const std::string* service = nullptr;
  };

  explicit FakePool(core::Ipv4Prefix range);

  std::optional<core::Ipv4> map(core::Ipv4 real, std::string_view service, Time now);
  std::optional<Hit> real_for(core::Ipv4 fake, Time now);
  std::optional<core::Ipv4> fake_for(core::Ipv4 real, Time now);
  std::size_t expire(Time idle_before);
  std::size_t size() const noexcept { return by_fake_.size(); }
  std::size_t capacity() const noexcept { return capacity_; }

private:
  struct Entry {
    core::Ipv4 real;
    std::string service;
    Time used{};
    std::list<std::uint32_t>::iterator pos;
  };

  void touch(Entry& e, Time now);
  void drop(std::uint32_t fake);

  core::Ipv4Prefix range_;
  std::size_t capacity_ = 0;
  std::size_t next_ = 0;
  std::unordered_map<std::uint32_t, Entry> by_fake_;
  std::unordered_map<std::uint32_t, std::uint32_t> by_real_;
  std::list<std::uint32_t> lru_;
};

}
