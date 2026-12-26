#include "server/policy/routing.hpp"

namespace roommate::server {

std::vector<std::string> Routing::load(DestinationPolicy* policy) {
  const auto catalog = policy != nullptr ? policy->catalog() : nullptr;
  std::vector<std::string> rejected;
  catalog_ = CatalogIndex::build(catalog.get(), &rejected, settings_.ipv6);
  return rejected;
}

std::vector<core::capsule::IpRange> Routing::routes(const Selection& s, bool ipv6) const {
  if (listed()) {
    return catalog_.routes(s, settings_.fake_range, settings_.gateway(), ipv6);
  }
  auto all = settings_.routes;
  if (ipv6) {
    all.push_back({core::Ipv6{0}, core::Ipv6{~core::uint128{0}}, 0});
  }
  return all;
}

std::vector<core::Ipv4> Routing::dns() const {
  return listed() ? std::vector<core::Ipv4>{settings_.gateway()} : settings_.dns;
}

std::optional<core::proto::RouteCatalog> Routing::announcement() const {
  if (!listed()) {
    return std::nullopt;
  }
  return core::proto::RouteCatalog{catalog_.version(), catalog_.sha256()};
}

std::optional<core::proto::CatalogReply> Routing::catalog(const std::string& version) const {
  if (!listed() || catalog_.version() != version) {
    return std::nullopt;
  }
  return catalog_.wire();
}

core::proto::RelaySites Routing::relay_sites() const {
  core::proto::RelaySites out{.all = !listed(), .services = {}};
  if (listed()) {
    for (const auto& s : catalog_.wire().services) {
      if (s.selected && !s.domains.empty()) {
        out.services.push_back({s.id, s.name, s.domains});
      }
    }
  }
  return out;
}

void Routing::choose(Selection& s, const std::vector<std::string>& services) const {
  if (listed()) {
    catalog_.choose(s, services);
  }
}

void Routing::update(Selection& s) const {
  if (listed()) {
    catalog_.update(s);
  }
}

}
