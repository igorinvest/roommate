#pragma once

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/base/ranges.hpp"
#include "core/wire/capsule.hpp"
#include "core/wire/proto.hpp"
#include "server/platform.hpp"

namespace roommate::server {

struct Selection {
  std::vector<std::string> services;
  bool defaults = false;
  core::IpSet allowed;
  std::vector<std::pair<std::string, std::string>> names;
};

// Wider ranges are taken only from services marked as reviewed.
inline constexpr std::uint8_t widest_prefix = 16;
inline constexpr std::uint8_t widest_prefix6 = 20;

class CatalogIndex {
public:
  // Without `ipv6` the catalog's IPv6 ranges are left out.
  static CatalogIndex build(const Catalog* catalog, std::vector<std::string>* rejected = nullptr, bool ipv6 = false);

  const std::string& version() const noexcept { return version_; }
  const std::string& sha256() const noexcept { return sha256_; }
  const core::proto::CatalogReply& wire() const noexcept { return wire_; }
  const std::vector<std::string>& defaults() const noexcept { return defaults_; }
  bool has(const std::string& id) const { return prefixes_.contains(id); }

  void choose(Selection& s, const std::vector<std::string>& services) const;
  void update(Selection& s) const;
  std::vector<core::capsule::IpRange> routes(const Selection& s, core::Ipv4Prefix fake_range, core::Ipv4 gateway,
                                             bool ipv6) const;

  static const std::string* service_for(const Selection& s, std::string_view name);
  static bool selects(const Selection& s, std::string_view service);

private:
  void refresh(Selection& s) const;

  std::string version_;
  std::string sha256_;
  core::proto::CatalogReply wire_;
  std::map<std::string, core::IpSet> prefixes_;
  std::map<std::string, std::vector<std::string>> domains_;
  std::vector<std::string> defaults_;
};

}
