#include "client/dns/dns_relay.hpp"

#include <algorithm>

#include <netinet/in.h>

#include "core/wire/packet.hpp"
#include "core/base/text.hpp"

namespace roommate::client {

std::optional<std::vector<std::string>> chosen_names(const std::optional<core::proto::CatalogReply>& catalog,
                                                     const std::vector<std::string>& services) {
  if (!catalog) {
    return std::nullopt;
  }
  std::vector<std::string> names;
  for (const auto& svc : catalog->services) {
    const bool chosen = services.empty() ? svc.selected
                                         : std::find(services.begin(), services.end(), svc.id) != services.end();
    if (!chosen) {
      continue;
    }
    for (const auto& name : svc.domains) {
      auto d = core::normalize_domain(name);
      if (!d.empty()) {
        names.push_back(std::move(d));
      }
    }
  }
  return names;
}

DnsRelay::DnsRelay(core::Loop& loop, Hooks hooks) : loop_(loop), hooks_(std::move(hooks)) {}

DnsRelay::~DnsRelay() { stop(); }

void DnsRelay::start(core::Ipv4 address, core::Ipv4 server_dns) {
  stop();
  address_ = address;
  server_dns_ = server_dns;
}

void DnsRelay::intercept(std::optional<core::Ipv4> system_dns) {
  intercept_ = std::make_unique<DnsIntercept>(loop_, hooks_.protect, [this](std::span<const std::uint8_t> p) {
    if (!from_tunnel(p)) {
      hooks_.to_tun(p);
    }
  });
  if (system_dns) {
    intercept_->set_upstream(core::Endpoint{*system_dns, 53});
  }
}

bool DnsRelay::set_system_dns(core::Ipv4 system_dns) {
  if (!intercept_) {
    return false;
  }
  const auto before = intercept_->upstream();
  intercept_->set_upstream(core::Endpoint{system_dns, 53});
  return !before || before->addr != system_dns;
}

bool DnsRelay::listen() {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(53);
  sa.sin_addr.s_addr = htonl(0x7f000001u);
  auto sock = core::UdpSocket::bind(loop_, core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)),
                                    [this](std::span<const std::uint8_t> d, const core::Address& from) {
                                      from_listener(d, from);
                                    });
  if (!sock) {
    return false;
  }
  listener_ = std::move(*sock);
  return true;
}

void DnsRelay::set_names(std::optional<std::vector<std::string>> names) {
  if (intercept_) {
    intercept_->set_names(std::move(names));
  }
}

bool DnsRelay::from_tun(std::span<const std::uint8_t> pkt) {
  if (!intercept_) {
    return false;
  }
  auto dst = core::packet::dst_v4(pkt);
  if (!dst || *dst != server_dns_) {
    return false;
  }
  auto u = core::packet::udp_v4(pkt);
  if (!u || u->dst_port != 53) {
    return true;
  }
  return intercept_->on_query(*u, hooks_.tunnel_up()) == DnsIntercept::Verdict::handled;
}

void DnsRelay::from_listener(std::span<const std::uint8_t> query, const core::Address& from) {
  if (!address_ || query.size() < 12) {
    return;
  }
  const auto now = loop_.now();
  std::erase_if(waits_, [now](const auto& kv) { return now - kv.second.since > std::chrono::seconds(10); });
  if (waits_.size() >= 1024) {
    return;
  }
  std::uint16_t port = 0;
  for (int i = 0; i < 4096; ++i) {
    next_port_ = static_cast<std::uint16_t>(next_port_ >= 65535 ? 49152 : next_port_ + 1);
    if (!waits_.contains(next_port_)) {
      port = next_port_;
      break;
    }
  }
  if (port == 0) {
    return;
  }
  waits_[port] = Wait{from, now};
  const core::packet::Udp4 u{*address_, server_dns_, port, 53, query};
  const bool up = hooks_.tunnel_up();
  if (!intercept_ && !up) {
    waits_.erase(port);
    return;
  }
  if (!intercept_ || intercept_->on_query(u, up) == DnsIntercept::Verdict::tunnel) {
    const auto pkt = core::packet::build_udp_v4(*address_, port, server_dns_, 53, query);
    if (pkt.empty() || !hooks_.to_tunnel(pkt)) {
      waits_.erase(port);
    }
  }
}

bool DnsRelay::from_tunnel(std::span<const std::uint8_t> pkt) {
  if (!listener_ || waits_.empty()) {
    return false;
  }
  auto u = core::packet::udp_v4(pkt);
  if (!u || u->src != server_dns_ || u->src_port != 53 || !address_ || u->dst != *address_) {
    return false;
  }
  auto it = waits_.find(u->dst_port);
  if (it == waits_.end()) {
    return false;
  }
  listener_->send(u->payload, it->second.from);
  waits_.erase(it);
  return true;
}

void DnsRelay::stop() {
  intercept_.reset();
  listener_.reset();
  waits_.clear();
  address_.reset();
}

}
