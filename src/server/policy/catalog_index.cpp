#include "server/policy/catalog_index.hpp"

#include <algorithm>

#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "core/dns/dns.hpp"
#include "server/settings.hpp"

namespace roommate::server {

CatalogIndex CatalogIndex::build(const Catalog* catalog, std::vector<std::string>* rejected, bool ipv6) {
  CatalogIndex out;
  if (catalog != nullptr) {
    out.version_ = catalog->version;
    out.wire_.version = catalog->version;
    for (const auto& svc : catalog->services) {
      core::IpSet ps;
      for (const auto& p : svc.prefixes) {
        if (p.addr.is_v6() && !ipv6) {
          continue;
        }
        if (p.len < (p.is_v4() ? widest_prefix : widest_prefix6) && !svc.reviewed) {
          if (rejected != nullptr) {
            rejected->push_back(svc.id);
          }
          continue;
        }
        ps.add(p);
      }
      core::proto::OfferedService w;
      w.id = svc.id;
      w.name = svc.name;
      w.domains = svc.domains;
      w.selected = svc.selected;
      if (svc.selected) {
        out.defaults_.push_back(svc.id);
      }
      for (const auto& p : ps.to_prefixes()) {
        w.prefixes.push_back(p.str());
      }
      out.wire_.services.push_back(std::move(w));
      out.prefixes_[svc.id] = std::move(ps);
      auto& names = out.domains_[svc.id];
      for (const auto& name : svc.domains) {
        auto d = core::normalize_domain(name);
        if (!d.empty()) {
          names.push_back(std::move(d));
        }
      }
    }
  }
  const auto json = core::proto::encode(out.wire_);
  out.sha256_ = core::hex_encode(core::crypto::sha256(core::crypto::bytes(json)));
  return out;
}

void CatalogIndex::choose(Selection& s, const std::vector<std::string>& services) const {
  s.services.clear();
  s.defaults = services.empty();
  for (const auto& id : s.defaults ? defaults_ : services) {
    if (has(id) && !selects(s, id)) {
      s.services.push_back(id);
    }
  }
  refresh(s);
}

void CatalogIndex::update(Selection& s) const {
  if (s.defaults) {
    s.services = defaults_;
  }
  std::erase_if(s.services, [this](const std::string& id) { return !has(id); });
  refresh(s);
}

void CatalogIndex::refresh(Selection& s) const {
  s.allowed = {};
  s.names.clear();
  for (const auto& id : s.services) {
    if (auto it = prefixes_.find(id); it != prefixes_.end()) {
      s.allowed.add(it->second);
    }
    if (auto it = domains_.find(id); it != domains_.end()) {
      for (const auto& d : it->second) {
        s.names.emplace_back(d, id);
      }
    }
  }
}

std::vector<core::capsule::IpRange> CatalogIndex::routes(const Selection& s, core::Ipv4Prefix fake_range,
                                                         core::Ipv4 gateway, bool ipv6) const {
  core::IpSet r = s.allowed;
  r.add(fake_range);
  r.add(core::Ipv4Prefix{gateway, 32});
  if (ipv6) {
    r.add(fake_range6);
  } else {
    r.v6 = {};
  }
  return core::capsule::to_ip_ranges(r);
}

const std::string* CatalogIndex::service_for(const Selection& s, std::string_view name) {
  const std::string* best = nullptr;
  std::size_t best_len = 0;
  for (const auto& [domain, id] : s.names) {
    if (domain.size() > best_len && core::dns::name_in(name, domain)) {
      best = &id;
      best_len = domain.size();
    }
  }
  return best;
}

bool CatalogIndex::selects(const Selection& s, std::string_view service) {
  return std::find(s.services.begin(), s.services.end(), service) != s.services.end();
}

}
