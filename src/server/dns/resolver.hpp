#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "core/base/net.hpp"
#include "core/io/loop.hpp"

namespace roommate::server {

// Finds the address of a name for the server itself, by asking one DNS server.
class Resolver {
public:
  using Done = std::function<void(std::optional<core::Ip>)>;

  Resolver(core::Loop& loop, std::optional<core::Endpoint> upstream, std::chrono::milliseconds timeout);
  ~Resolver();
  Resolver(const Resolver&) = delete;
  Resolver& operator=(const Resolver&) = delete;

  // `name` in lower case. `done` is called later, never from inside this call; nothing if there is no address.
  // With `ipv6`, a name that has no IPv4 address may get an IPv6 one.
  void lookup(const std::string& name, bool ipv6, Done done);
  // Drops the lookups under way; their `done` is not called.
  void cancel();

private:
  struct Pending;

  void start(const std::string& name, std::uint16_t type, Done done);
  void ask(Pending& p);
  void finish(std::uint64_t key, std::optional<core::Ip> found);

  core::Loop& loop_;
  std::optional<core::Endpoint> upstream_;
  std::chrono::milliseconds timeout_;
  std::map<std::uint64_t, std::unique_ptr<Pending>> pending_;
  std::uint64_t next_ = 0;
};

}
