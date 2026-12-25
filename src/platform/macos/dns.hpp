#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"

namespace roommate::platform::mac {

class DnsOverride {
public:
  DnsOverride(std::string tag, std::filesystem::path backup);
  ~DnsOverride();
  DnsOverride(const DnsOverride&) = delete;
  DnsOverride& operator=(const DnsOverride&) = delete;

  core::Status apply(const std::vector<core::Ipv4>& servers);
  void revert();

  // The resolvers of the network in use, from its network service: what the operator set by hand, else what the
  // network gave. The global setting would be the tunnel's own while one is up.
  static std::vector<core::Ipv4> system_servers(const std::string& tag);
  // The same while this override is in place.
  std::vector<core::Ipv4> original_servers() const;
  static void restore(const std::string& tag, const std::filesystem::path& backup);

  struct Impl;

private:
  std::unique_ptr<Impl> impl_;
};

}
