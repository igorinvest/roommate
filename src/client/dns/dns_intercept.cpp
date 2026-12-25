#include "client/dns/dns_intercept.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include "core/dns/dns.hpp"
#include "core/io/udp.hpp"

namespace roommate::client {

namespace {

constexpr std::string_view canary = "use-application-dns.net";
constexpr std::size_t max_pending = 128;

}

struct DnsIntercept::Pending {
  core::Ipv4 client;
  core::Ipv4 resolver;
  std::uint16_t port = 0;
  std::uint16_t id = 0;
  std::unique_ptr<core::UdpSocket> sock;
  std::unique_ptr<core::Timer> timer;
};

DnsIntercept::DnsIntercept(core::Loop& loop, std::function<void(int)> protect,
                           std::function<void(std::span<const std::uint8_t>)> to_tun)
    : loop_(loop), protect_(std::move(protect)), to_tun_(std::move(to_tun)), alive_(std::make_shared<bool>(true)) {}

DnsIntercept::~DnsIntercept() { *alive_ = false; }

void DnsIntercept::set_names(std::optional<std::vector<std::string>> names) { names_ = std::move(names); }

void DnsIntercept::set_upstream(std::optional<core::Endpoint> upstream) { upstream_ = upstream; }

DnsIntercept::Verdict DnsIntercept::on_query(const core::packet::Udp4& u, bool tunnel_up) {
  auto q = core::dns::parse_query(u.payload);
  if (!q) {
    ++stats_.failed;
    return Verdict::handled;
  }
  const auto& name = q->question.name;
  if (name == canary) {
    ++stats_.refused_local;
    reply(u, static_cast<std::uint8_t>(core::dns::Rcode::nxdomain));
    return Verdict::handled;
  }
  if (!names_) {
    ++stats_.failed;
    reply(u, static_cast<std::uint8_t>(core::dns::Rcode::servfail));
    return Verdict::handled;
  }
  for (const auto& d : *names_) {
    if (core::dns::name_in(name, d)) {
      if (!tunnel_up) {
        ++stats_.failed;
        reply(u, static_cast<std::uint8_t>(core::dns::Rcode::servfail));
        return Verdict::handled;
      }
      ++stats_.tunneled;
      return Verdict::tunnel;
    }
  }
  forward(u);
  return Verdict::handled;
}

void DnsIntercept::reply(const core::packet::Udp4& u, std::uint8_t rcode) {
  auto q = core::dns::parse_query(u.payload);
  if (!q) {
    return;
  }
  const auto payload = core::dns::build_answer(*q, static_cast<core::dns::Rcode>(rcode), {});
  if (payload.empty()) {
    return;
  }
  const auto pkt = core::packet::build_udp_v4(u.dst, u.dst_port, u.src, u.src_port, payload);
  if (!pkt.empty()) {
    to_tun_(pkt);
  }
}

void DnsIntercept::forward(const core::packet::Udp4& u) {
  if (!upstream_ || pending_.size() >= max_pending || u.payload.size() < 12) {
    ++stats_.failed;
    reply(u, static_cast<std::uint8_t>(core::dns::Rcode::servfail));
    return;
  }
  auto p = std::make_unique<Pending>();
  p->client = u.src;
  p->resolver = u.dst;
  p->port = u.src_port;
  p->id = static_cast<std::uint16_t>((u.payload[0] << 8) | u.payload[1]);
  const auto key = next_++;
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(upstream_->port);
  sa.sin_addr.s_addr = htonl(upstream_->addr.value);
  const auto to = core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
  auto sock = core::UdpSocket::connect(
      loop_, to,
      [this, key](std::span<const std::uint8_t> data, const core::Address&) {
        auto it = pending_.find(key);
        if (it == pending_.end() || !it->second->sock || data.size() < 12) {
          return;
        }
        const auto& p = *it->second;
        const auto id = static_cast<std::uint16_t>((data[0] << 8) | data[1]);
        if (id != p.id || (data[2] & 0x80u) == 0) {
          return;
        }
        const auto pkt = core::packet::build_udp_v4(p.resolver, 53, p.client, p.port, data);
        if (!pkt.empty()) {
          to_tun_(pkt);
        }
        ++stats_.forwarded;
        done(key);
      },
      protect_ ? core::UdpSocket::PrepareFn(protect_) : nullptr);
  if (!sock || !(*sock)->send(u.payload, to)) {
    ++stats_.failed;
    reply(u, static_cast<std::uint8_t>(core::dns::Rcode::servfail));
    return;
  }
  p->sock = std::move(*sock);
  p->timer = std::make_unique<core::Timer>(loop_);
  p->timer->start(std::chrono::seconds(4), [this, key] {
    ++stats_.failed;
    done(key);
  });
  pending_.emplace(key, std::move(p));
}

void DnsIntercept::done(std::uint64_t key) {
  auto it = pending_.find(key);
  if (it == pending_.end() || !it->second->sock) {
    return;
  }
  it->second->timer->stop();
  auto held = std::shared_ptr<core::UdpSocket>(std::move(it->second->sock));
  loop_.post([this, key, held, alive = alive_]() mutable {
    held.reset();
    if (*alive) {
      pending_.erase(key);
    }
  });
}

}
