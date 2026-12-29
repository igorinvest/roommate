#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/base/lifetime.hpp"
#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/io/socket.hpp"
#include "core/wire/packet.hpp"

namespace roommate::client {

class DnsIntercept {
public:
  enum class Verdict : std::uint8_t { tunnel, handled };

  struct Stats {
    std::uint64_t tunneled = 0;
    std::uint64_t forwarded = 0;
    std::uint64_t refused_local = 0;
    std::uint64_t failed = 0;
  };

  DnsIntercept(core::Loop& loop, core::ProtectSocket protect,
               std::function<void(std::span<const std::uint8_t>)> to_tun);
  ~DnsIntercept();
  DnsIntercept(const DnsIntercept&) = delete;
  DnsIntercept& operator=(const DnsIntercept&) = delete;

  void set_names(std::optional<std::vector<std::string>> names);
  void set_upstream(std::optional<core::Endpoint> upstream);
  std::optional<core::Endpoint> upstream() const noexcept { return upstream_; }
  Verdict on_query(const core::packet::Udp4& u, bool tunnel_up);
  const Stats& stats() const noexcept { return stats_; }
  std::size_t pending() const noexcept { return pending_.size(); }

private:
  struct Pending;
  void reply(const core::packet::Udp4& u, std::uint8_t rcode);
  void forward(const core::packet::Udp4& u);
  void done(std::uint64_t key);

  core::Loop& loop_;
  core::ProtectSocket protect_;
  std::function<void(std::span<const std::uint8_t>)> to_tun_;
  std::optional<std::vector<std::string>> names_;
  std::optional<core::Endpoint> upstream_;
  std::map<std::uint64_t, std::unique_ptr<Pending>> pending_;
  std::uint64_t next_ = 0;
  Stats stats_;
  core::Lifetime lifetime_;
};

}
