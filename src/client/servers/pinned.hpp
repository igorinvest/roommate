#pragma once

#include <chrono>
#include <cstddef>
#include <map>
#include <optional>

#include "core/base/net.hpp"
#include "core/wire/packet.hpp"

namespace roommate::client {

// Which server carries a conversation with an address that is not a stand-in. It stays there when the order changes or
// the server that comes first is back: another one could not go on with it.
class Pinned {
public:
  using Time = std::chrono::milliseconds;
  struct Key {
    std::uint8_t protocol = 0;
    std::uint16_t here = 0;
    std::uint16_t there = 0;
    core::Ipv4 site;
    friend auto operator<=>(const Key&, const Key&) = default;
  };

  std::optional<std::size_t> find(const Key& key, Time now) {
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
      return std::nullopt;
    }
    it->second.used = now;
    return it->second.server;
  }
  void pin(const Key& key, std::size_t server, Time now) {
    if (entries_.size() < most || entries_.contains(key)) {
      entries_[key] = {server, now};
    }
  }
  void forget(std::size_t server) {
    std::erase_if(entries_, [server](const auto& e) { return e.second.server == server; });
  }
  void expire(Time idle_before) {
    std::erase_if(entries_, [idle_before](const auto& e) { return e.second.used < idle_before; });
  }

private:
  static constexpr std::size_t most = 16384;
  struct Entry {
    std::size_t server = 0;
    Time used{};
  };
  std::map<Key, Entry> entries_;
};

}
