#include "client/servers/order.hpp"

#include <algorithm>
#include <numeric>

#include "core/base/text.hpp"

namespace roommate::client {

bool Offer::lists(std::string_view name) const {
  if (everything) {
    return true;
  }
  // The name itself, then what follows each dot.
  while (!name.empty()) {
    if (names.contains(std::string(name))) {
      return true;
    }
    const auto dot = name.find('.');
    if (dot == std::string_view::npos) {
      return false;
    }
    name.remove_prefix(dot + 1);
  }
  return false;
}

Offer offer_from(const core::proto::CatalogReply& list, const std::vector<std::string>& services) {
  Offer out;
  for (const auto& s : list.services) {
    const bool on = services.empty() ? s.selected : std::find(services.begin(), services.end(), s.id) != services.end();
    if (!on) {
      continue;
    }
    for (const auto& name : s.domains) {
      if (auto d = core::normalize_domain(name); !d.empty()) {
        out.names.insert(std::move(d));
      }
    }
    for (const auto& text : s.prefixes) {
      if (const auto p = core::Ipv4Prefix::parse(text)) {
        out.ranges.add(*p);
      }
    }
  }
  return out;
}

Order::Order(std::size_t count) : servers_(count), sequence_(count) {
  std::iota(sequence_.begin(), sequence_.end(), std::size_t{0});
}

bool Order::arrange(std::vector<std::size_t> sequence) {
  auto sorted = sequence;
  std::sort(sorted.begin(), sorted.end());
  for (std::size_t i = 0; i < sorted.size(); ++i) {
    if (sorted[i] != i) {
      return false;
    }
  }
  if (sequence.size() != servers_.size()) {
    return false;
  }
  sequence_ = std::move(sequence);
  return true;
}

template <typename Has>
Order::Way Order::choose(Has has) const {
  bool listed = false;
  for (const auto i : sequence_) {
    const auto& s = servers_[i];
    if (!has(s.offer)) {
      continue;
    }
    // The first one is worth waiting for while it connects; another one has to be there.
    if (!listed ? s.reach != Reach::down : s.takes_over && s.reach == Reach::up) {
      return {Way::Kind::server, i};
    }
    listed = true;
  }
  return {listed ? Way::Kind::unreachable : Way::Kind::direct, 0};
}

Order::Way Order::for_name(std::string_view name) const {
  return choose([name](const Offer& o) { return o.lists(name); });
}

Order::Way Order::for_address(core::Ipv4 a) const {
  return choose([a](const Offer& o) { return o.covers(a); });
}

bool Order::wanted(std::size_t server) const {
  for (const auto i : sequence_) {
    if (i == server) {
      return true;
    }
    if (servers_[i].offer.everything && servers_[i].reach != Reach::down) {
      return false;
    }
  }
  return false;
}

core::RangeSet Order::covered() const {
  core::RangeSet out;
  for (const auto& s : servers_) {
    if (s.offer.everything) {
      out.add(core::Ipv4Prefix{core::Ipv4{0}, 0});
      return out;
    }
    out.add(s.offer.ranges);
  }
  return out;
}

}
