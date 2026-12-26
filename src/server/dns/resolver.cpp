#include "server/dns/resolver.hpp"

#include <vector>

#include "core/base/crypto.hpp"
#include "core/dns/dns.hpp"
#include "core/io/udp.hpp"

namespace roommate::server {

namespace {

// Questions and answers get lost, so the question is asked again until the time is up.
constexpr int attempts = 3;

}

struct Resolver::Pending {
  Pending(core::Loop& loop) : timer(loop) {}
  std::uint16_t id = 0;
  core::dns::Question question;
  Done done;
  int asked = 0;
  std::unique_ptr<core::UdpSocket> sock;
  core::Timer timer;
};

Resolver::Resolver(core::Loop& loop, std::optional<core::Endpoint> upstream, std::chrono::milliseconds timeout)
    : loop_(loop), upstream_(upstream), timeout_(timeout) {}

Resolver::~Resolver() = default;

void Resolver::lookup(const std::string& name, bool ipv6, Done done) {
  if (!ipv6) {
    start(name, core::dns::type_a, std::move(done));
    return;
  }
  start(name, core::dns::type_a, [this, name, done = std::move(done)](std::optional<core::Ip> found) {
    if (found) {
      done(found);
    } else {
      start(name, core::dns::type_aaaa, done);
    }
  });
}

void Resolver::start(const std::string& name, std::uint16_t type, Done done) {
  const auto key = next_++;
  auto owned = std::make_unique<Pending>(loop_);
  auto& p = *owned;
  p.question.name = name;
  p.question.type = type;
  p.done = std::move(done);
  core::crypto::random_bytes(std::span(reinterpret_cast<std::uint8_t*>(&p.id), sizeof(p.id)));
  pending_.emplace(key, std::move(owned));
  if (upstream_) {
    // A port of its own for each question makes a forged answer harder.
    auto sock = core::UdpSocket::connect(
        loop_, core::Address::from(*upstream_), [this, key](std::span<const std::uint8_t> data, const core::Address&) {
          auto it = pending_.find(key);
          const auto a = core::dns::parse_answer(data);
          if (it == pending_.end() || !a || a->id != it->second->id || a->question.name != it->second->question.name ||
              a->question.type != it->second->question.type) {
            return;
          }
          const bool found = a->rcode == core::dns::Rcode::noerror && !a->records.empty();
          finish(key, found ? std::optional(a->records.front().addr) : std::nullopt);
        });
    if (sock) {
      p.sock = std::move(*sock);
    }
  }
  if (!p.sock) {
    p.timer.start(std::chrono::milliseconds{0}, [this, key] { finish(key, std::nullopt); });
    return;
  }
  p.timer.start(timeout_ / attempts, timeout_ / attempts, [this, key] {
    auto it = pending_.find(key);
    if (it == pending_.end()) {
      return;
    }
    if (it->second->asked == attempts) {
      finish(key, std::nullopt);
    } else {
      ask(*it->second);
    }
  });
  ask(p);
}

void Resolver::cancel() { pending_.clear(); }

void Resolver::ask(Pending& p) {
  ++p.asked;
  const auto wire = core::dns::build_query(p.id, p.question);
  if (!wire.empty()) {
    (void)p.sock->send(wire, core::Address::from(*upstream_));
  }
}

void Resolver::finish(std::uint64_t key, std::optional<core::Ip> found) {
  auto it = pending_.find(key);
  if (it == pending_.end()) {
    return;
  }
  // The socket or the timer may be the caller, so they go on the next turn of the loop.
  std::shared_ptr<Pending> p = std::move(it->second);
  pending_.erase(it);
  p->timer.stop();
  loop_.post([p] {});
  auto done = std::move(p->done);
  done(found);
}

}
