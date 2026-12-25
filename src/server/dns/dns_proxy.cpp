#include "server/dns/dns_proxy.hpp"

#include <algorithm>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "core/base/crypto.hpp"
#include "core/io/udp.hpp"

namespace roommate::server {

struct DnsProxy::Pending {
  core::auth::SessionId session{};
  std::string service;
  core::dns::Query query;
  std::uint16_t port = 0;
  std::uint16_t upstream_id = 0;
  std::unique_ptr<core::UdpSocket> sock;
  std::unique_ptr<core::Timer> timer;
};

DnsProxy::DnsProxy(core::Loop& loop, DnsProxySettings settings, Find find, Send send)
    : loop_(loop), settings_(settings), find_(std::move(find)), send_(std::move(send)) {}

DnsProxy::~DnsProxy() = default;

void DnsProxy::query(const DnsClient& client, const core::packet::Udp4& udp) {
  using core::dns::Rcode;
  counters_.queries.fetch_add(1, std::memory_order_relaxed);
  auto q = core::dns::parse_query(udp.payload);
  if (!q) {
    counters_.failed.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const std::string* svc =
      client.selection != nullptr ? CatalogIndex::service_for(*client.selection, q->question.name) : nullptr;
  if (svc == nullptr || q->question.cls != core::dns::class_in) {
    counters_.refused.fetch_add(1, std::memory_order_relaxed);
    reply(client, *q, udp.src_port, Rcode::refused, {});
    return;
  }
  if (q->question.type != core::dns::type_a) {
    reply(client, *q, udp.src_port, Rcode::noerror, {});
    return;
  }
  const auto busy = inflight_.find(client.id);
  if (!settings_.upstream || (busy != inflight_.end() && busy->second >= settings_.max_inflight)) {
    counters_.failed.fetch_add(1, std::memory_order_relaxed);
    reply(client, *q, udp.src_port, Rcode::servfail, {});
    return;
  }
  auto p = std::make_unique<Pending>();
  p->session = client.id;
  p->service = *svc;
  p->query = *q;
  p->port = udp.src_port;
  core::crypto::random_bytes(std::span(reinterpret_cast<std::uint8_t*>(&p->upstream_id), sizeof(p->upstream_id)));
  const auto key = next_++;
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(settings_.upstream_port);
  sa.sin_addr.s_addr = htonl(settings_.upstream->value);
  const auto to = core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
  auto sock = core::UdpSocket::connect(loop_, to, [this, key](std::span<const std::uint8_t> data, const core::Address&) {
    auto it = pending_.find(key);
    if (it == pending_.end()) {
      return;
    }
    auto a = core::dns::parse_answer(data);
    const auto& want = it->second->query.question;
    if (!a || a->id != it->second->upstream_id || a->question.name != want.name || a->question.type != want.type) {
      return;
    }
    done(key, a);
  });
  const auto wire = core::dns::build_query(p->upstream_id, q->question);
  if (!sock || wire.empty() || !(*sock)->send(wire, to)) {
    counters_.failed.fetch_add(1, std::memory_order_relaxed);
    reply(client, *q, udp.src_port, Rcode::servfail, {});
    return;
  }
  p->sock = std::move(*sock);
  p->timer = std::make_unique<core::Timer>(loop_);
  p->timer->start(std::chrono::milliseconds(settings_.timeout_ms), [this, key] { done(key, std::nullopt); });
  ++inflight_[client.id];
  pending_.emplace(key, std::move(p));
}

void DnsProxy::done(std::uint64_t key, const std::optional<core::dns::Answer>& answer) {
  using core::dns::Rcode;
  auto it = pending_.find(key);
  if (it == pending_.end() || !it->second->sock) {
    return;
  }
  auto& p = *it->second;
  p.timer->stop();
  if (auto in = inflight_.find(p.session); in != inflight_.end() && --in->second == 0) {
    inflight_.erase(in);
  }
  if (auto client = find_(p.session); client && client->selection != nullptr) {
    if (!answer || (answer->rcode != Rcode::noerror && answer->rcode != Rcode::nxdomain)) {
      counters_.failed.fetch_add(1, std::memory_order_relaxed);
      reply(*client, p.query, p.port, Rcode::servfail, {});
    } else {
      std::vector<core::dns::Record> out;
      auto& pool = fakes_.try_emplace(client->user, settings_.fake_range).first->second;
      for (const auto& r : answer->records) {
        const auto ttl = std::min<std::uint32_t>(r.ttl, 300);
        if (client->selection->allowed.contains(r.addr)) {
          out.push_back({r.addr, ttl});
        } else if (auto fake = pool.map(r.addr, p.service, loop_.now())) {
          out.push_back({*fake, ttl});
        }
      }
      if (pool.size() == 0) {
        fakes_.erase(client->user);
      }
      reply(*client, p.query, p.port, answer->rcode, out);
      count_fakes();
    }
  }
  auto sock = std::move(p.sock);
  loop_.post([this, key, held = std::shared_ptr<core::UdpSocket>(std::move(sock))]() mutable {
    held.reset();
    pending_.erase(key);
  });
}

void DnsProxy::reply(const DnsClient& client, const core::dns::Query& q, std::uint16_t port, core::dns::Rcode rcode,
                     std::span<const core::dns::Record> records) {
  const auto payload = core::dns::build_answer(q, rcode, records);
  if (payload.empty()) {
    return;
  }
  send_(client.ip, core::packet::build_udp_v4(settings_.gateway, 53, client.ip, port, payload));
}

std::optional<FakePool::Hit> DnsProxy::real_for(const std::string& user, core::Ipv4 fake) {
  auto pool = fakes_.find(user);
  return pool == fakes_.end() ? std::nullopt : pool->second.real_for(fake, loop_.now());
}

std::optional<core::Ipv4> DnsProxy::fake_for(const std::string& user, core::Ipv4 real) {
  auto pool = fakes_.find(user);
  return pool == fakes_.end() ? std::nullopt : pool->second.fake_for(real, loop_.now());
}

void DnsProxy::sweep() {
  const auto now = loop_.now();
  const auto idle = std::chrono::milliseconds(std::chrono::seconds(settings_.fake_idle_s));
  const auto cutoff = now > idle ? now - idle : std::chrono::milliseconds{0};
  for (auto it = fakes_.begin(); it != fakes_.end();) {
    it->second.expire(cutoff);
    it = it->second.size() == 0 ? fakes_.erase(it) : std::next(it);
  }
  count_fakes();
}

void DnsProxy::cancel() {
  pending_.clear();
  inflight_.clear();
}

void DnsProxy::count_fakes() {
  std::size_t total = 0;
  for (const auto& [user, f] : fakes_) {
    total += f.size();
  }
  counters_.fake_ips.store(total, std::memory_order_relaxed);
}

}
