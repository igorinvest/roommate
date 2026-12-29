#include "client/servers/name_switch.hpp"

#include <algorithm>
#include <vector>

#include "core/base/crypto.hpp"

namespace roommate::client {

namespace {

namespace dns = core::dns;

constexpr std::string_view canary = "use-application-dns.net";
constexpr std::uint16_t first_port = 49152;
constexpr std::size_t max_waits = 512;
constexpr auto longest_wait = std::chrono::seconds(10);
// How long the device may keep an answer. When a site moves to another server, it does so after this long at the
// latest.
constexpr std::uint32_t longest_ttl_s = 30;

}

NameSwitch::NameSwitch(core::Loop& loop, Hooks hooks)
    : loop_(loop),
      hooks_(std::move(hooks)),
      direct_(loop, hooks_.protect, [this](std::span<const std::uint8_t> p) { hooks_.to_device(p); }),
      next_port_(static_cast<std::uint16_t>(first_port + core::crypto::random_u64() % (65536 - first_port))) {
  direct_.set_names(std::vector<std::string>{});
}

void NameSwitch::set_network_dns(std::optional<core::Ipv4> resolver) {
  direct_.set_upstream(resolver ? std::optional(core::Endpoint{*resolver, 53}) : std::nullopt);
}

void NameSwitch::reply(const core::packet::Udp4& to, std::span<const std::uint8_t> answer) {
  if (const auto pkt = core::packet::build_udp_v4(to.dst, to.dst_port, to.src, to.src_port, answer);
      !answer.empty() && !pkt.empty()) {
    hooks_.to_device(pkt);
  }
}

std::optional<std::uint16_t> NameSwitch::free_port() {
  const auto now = loop_.now();
  std::erase_if(waits_, [now](const auto& w) { return now - w.second.since > longest_wait; });
  if (waits_.size() >= max_waits) {
    return std::nullopt;
  }
  do {
    next_port_ = next_port_ == 65535 ? first_port : static_cast<std::uint16_t>(next_port_ + 1);
  } while (waits_.contains(next_port_));
  return next_port_;
}

void NameSwitch::query(const core::packet::Udp4& u) {
  const auto q = dns::parse_query(u.payload);
  if (!q) {
    return;
  }
  const auto& question = q->question;
  const auto way = question.name == canary ? Order::Way{} : hooks_.way(question.name);
  if (way.kind == Order::Way::Kind::direct) {
    (void)direct_.on_query(u, true);
    return;
  }
  // The device has no IPv6 address while it uses several servers, so it gets none for a site that it cannot reach any
  // other way. A server with a list answers only for IPv4 addresses.
  if (way.kind == Order::Way::Kind::server &&
      (question.type == dns::type_aaaa || (question.type != dns::type_a && !hooks_.everything(way.server)))) {
    reply(u, dns::build_answer(*q, dns::Rcode::noerror, {}));
    return;
  }
  const auto port = way.kind == Order::Way::Kind::server ? free_port() : std::nullopt;
  if (!port || !hooks_.ask(way.server, *port, u.payload)) {
    reply(u, dns::build_answer(*q, dns::Rcode::servfail, {}));
    return;
  }
  waits_[*port] = Wait{way.server, {u.src, u.dst, u.src_port, u.dst_port, {}}, *q, loop_.now()};
}

bool NameSwitch::answer(std::size_t server, const core::packet::Udp4& u) {
  const auto it = waits_.find(u.dst_port);
  if (it == waits_.end() || it->second.server != server) {
    return false;
  }
  const auto& wait = it->second;
  const auto a = dns::parse_answer(u.payload);
  if (!a || a->id != wait.query.id || a->question.name != wait.query.question.name ||
      a->question.type != wait.query.question.type) {
    return true;
  }
  if (hooks_.everything(server)) {
    std::vector<std::uint8_t> bytes(u.payload.begin(), u.payload.end());
    dns::limit_ttl(bytes, longest_ttl_s);
    reply(wait.from, bytes);
  } else {
    std::vector<dns::Record> records;
    for (const auto& r : a->records) {
      if (r.addr.is_v4()) {
        records.push_back({hooks_.address(server, r.addr.v4()), std::min(r.ttl, longest_ttl_s)});
      }
    }
    reply(wait.from, dns::build_answer(wait.query, a->rcode, records));
  }
  waits_.erase(it);
  return true;
}

}
