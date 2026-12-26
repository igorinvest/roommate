#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

#include "core/base/net.hpp"
#include "core/dns/dns.hpp"
#include "core/io/loop.hpp"
#include "core/wire/auth.hpp"
#include "core/wire/packet.hpp"
#include "server/counter.hpp"
#include "server/dns/fake_ip.hpp"
#include "server/policy/catalog_index.hpp"

namespace roommate::server {

struct DnsProxySettings {
  std::optional<core::Ipv4> upstream;
  std::uint16_t upstream_port = 53;
  core::Ipv4 gateway;
  core::Ipv4Prefix fake_range;
  std::optional<core::Ipv6Prefix> fake_range6;
  unsigned timeout_ms = 2000;
  unsigned fake_idle_s = 3600;
  unsigned max_inflight = 64;
};

struct DnsClient {
  core::auth::SessionId id{};
  std::string user;
  core::Ipv4 ip;
  const Selection* selection = nullptr;
  // Whether this client has IPv6; without it, it hears of no IPv6 addresses.
  bool ipv6 = false;
};

struct DnsCounters {
  Counter queries;
  Counter refused;
  Counter failed;
  Counter fake_ips;
};

class DnsProxy {
public:
  using Find = std::function<std::optional<DnsClient>(const core::auth::SessionId&)>;
  using Send = std::function<void(core::Ipv4 client, std::span<const std::uint8_t> packet)>;

  DnsProxy(core::Loop& loop, DnsProxySettings settings, Find find, Send send);
  ~DnsProxy();
  DnsProxy(const DnsProxy&) = delete;
  DnsProxy& operator=(const DnsProxy&) = delete;

  void query(const DnsClient& client, const core::packet::Udp4& udp);
  std::optional<FakePool::Hit> real_for(const std::string& user, const core::Ip& fake);
  std::optional<core::Ip> fake_for(const std::string& user, const core::Ip& real);
  bool has_fakes() const noexcept { return !fakes_.empty(); }
  void sweep();
  void cancel();
  const DnsCounters& counters() const noexcept { return counters_; }

private:
  struct Pending;

  void done(std::uint64_t key, const std::optional<core::dns::Answer>& answer);
  void reply(const DnsClient& client, const core::dns::Query& q, std::uint16_t port, core::dns::Rcode rcode,
             std::span<const core::dns::Record> records);
  void count_fakes();

  core::Loop& loop_;
  DnsProxySettings settings_;
  Find find_;
  Send send_;
  std::map<std::uint64_t, std::unique_ptr<Pending>> pending_;
  std::map<core::auth::SessionId, unsigned> inflight_;
  std::unordered_map<std::string, FakePool> fakes_;
  std::uint64_t next_ = 0;
  DnsCounters counters_;
};

}
