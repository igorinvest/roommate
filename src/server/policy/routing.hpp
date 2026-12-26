#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/base/net.hpp"
#include "core/wire/capsule.hpp"
#include "core/wire/proto.hpp"
#include "server/platform.hpp"
#include "server/policy/catalog_index.hpp"
#include "server/settings.hpp"

namespace roommate::server {

// What clients are told to send through the VPN: everything, or in listed mode the services each of them
// chose from the catalog.
class Routing {
public:
  // `settings` must outlive this object.
  explicit Routing(const ServerSettings& settings) : settings_(settings) {}

  bool listed() const noexcept { return settings_.routing == RoutingMode::listed; }
  // Reads the catalog again. Returns the services with an address range that cannot be used.
  std::vector<std::string> load(DestinationPolicy* policy);

  // IPv6 is for clients that have an IPv6 address.
  std::vector<core::capsule::IpRange> routes(const Selection& s, bool ipv6) const;
  std::vector<core::Ipv4> dns() const;

  // What the relay serves: any site, or in listed mode the services that are on by default.
  core::proto::RelaySites relay_sites() const;

  // Only in listed mode; otherwise they return nothing or do nothing.
  std::optional<core::proto::RouteCatalog> announcement() const;
  std::optional<core::proto::CatalogReply> catalog(const std::string& version) const;
  void choose(Selection& s, const std::vector<std::string>& services) const;
  void update(Selection& s) const;

private:
  const ServerSettings& settings_;
  CatalogIndex catalog_;
};

}
