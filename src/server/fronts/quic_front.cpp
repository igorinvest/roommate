#include "server/fronts/quic_front.hpp"

#include <atomic>
#include <chrono>
#include <unordered_map>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "server/stream_relay.hpp"
#include "core/wire/auth.hpp"
#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "server/fronts/quic_token.hpp"
#include "core/io/udp.hpp"

namespace roommate::server {

using log::Event;
using log::Field;
using log::Level;
namespace quic = core::quic;

namespace {

std::uint64_t unix_now() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

core::Address to_address(const core::Endpoint& e) {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(e.port);
  sa.sin_addr.s_addr = htonl(e.addr.value);
  return core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
}

}

struct QuicFront::Impl {
  struct Entry {
    std::unique_ptr<quic::Conn> conn;
    core::auth::SessionId session{};
    Session* bound = nullptr;
    // After conn: it goes first and closes its sockets while the connection still exists.
    std::unique_ptr<StreamRelay> relay;
  };

  Shard& shard;
  QuicSettings settings;
  std::shared_ptr<quic::TlsContext> tls;
  std::unique_ptr<core::UdpSocket> sock;
  quic_token::Key token_key = core::crypto::random_array<quic_token::key_size>();
  std::array<std::uint8_t, 32> reset_secret = core::crypto::random_array<32>();
  quic_token::MemoryReplayCache replay;
  std::unordered_map<quic::Conn*, Entry> conns;
  std::unordered_map<std::string, quic::Conn*> by_cid;

  Impl(Shard& s, QuicSettings st) : shard(s), settings(std::move(st)) {}

  ~Impl() {
    for (auto& [c, e] : conns) {
      unbind(e, false);
      c->close();
    }
    conns.clear();
    by_cid.clear();
    sock.reset();
  }

  void unbind(Entry& e, bool notify) {
    if (e.bound == nullptr) {
      return;
    }
    Session* s = e.bound;
    e.bound = nullptr;
    if (s->quic == e.conn.get()) {
      s->quic = nullptr;
      s->tunnel->set_pipe(s->ws_pipe.get());
      s->quic_pipe.reset();
      if (notify) {
        shard.transport_event(*s, core::transport::TransportEvent::quic_lost);
      }
    }
  }

  void on_recv(std::span<const std::uint8_t> pkt, const core::Address& from) {
    auto dcid = quic::packet_dcid(pkt);
    if (!dcid) {
      shard.counters().quic_ignored.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (auto it = by_cid.find(*dcid); it != by_cid.end()) {
      it->second->on_packet(pkt, from);
      return;
    }
    auto init = quic::parse_initial(pkt);
    if (!init || init->token.empty()) {
      shard.counters().quic_ignored.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    auto claims = quic_token::verify(token_key, init->token, unix_now(), replay);
    if (!claims || claims->shard != 0 || shard.find_session(claims->session) == nullptr) {
      shard.counters().quic_ignored.fetch_add(1, std::memory_order_relaxed);
      shard.log(Level::debug, Event::quic_rejected,
                {{Field::code, static_cast<std::int64_t>(claims ? core::Errc::rejected : claims.error())}});
      return;
    }
    accept(pkt, from, claims->session);
  }

  void accept(std::span<const std::uint8_t> pkt, const core::Address& from, const core::auth::SessionId& sid) {
    auto slot = std::make_shared<quic::Conn*>(nullptr);
    quic::ConnCallbacks cb;
    cb.send = [this](std::span<const std::uint8_t> d, const core::Address& to) { sock->send(d, to); };
    cb.on_request = [this, slot](const quic::QuicRequest& r) { return on_request(*slot, r); };
    cb.on_capsule = [this, slot](core::capsule::View v) {
      if (auto* e = entry(*slot); e != nullptr && e->bound != nullptr) {
        (void)e->bound->tunnel->on_capsule(v);
      }
    };
    cb.on_datagram = [this, slot](std::span<const std::uint8_t> d) {
      if (auto* e = entry(*slot); e != nullptr && e->bound != nullptr) {
        (void)e->bound->tunnel->on_datagram(d);
      }
    };
    cb.on_cid_new = [this, slot](const std::string& k) { by_cid[k] = *slot; };
    cb.on_cid_retired = [this](const std::string& k) { by_cid.erase(k); };
    cb.on_closed = [this, slot](core::Errc) { on_closed(*slot); };
    auto relay_of = [this, slot]() -> StreamRelay* {
      auto* e = entry(*slot);
      return e == nullptr ? nullptr : e->relay.get();
    };
    cb.on_connect = [relay_of](std::int64_t id, std::string_view a) {
      if (auto* r = relay_of()) {
        r->on_connect(id, a);
      }
    };
    cb.on_stream_data = [relay_of](std::int64_t id, std::span<const std::uint8_t> d) {
      if (auto* r = relay_of()) {
        r->on_data(id, d);
      }
    };
    cb.on_stream_fin = [relay_of](std::int64_t id) {
      if (auto* r = relay_of()) {
        r->on_fin(id);
      }
    };
    cb.on_stream_closed = [relay_of](std::int64_t id) {
      if (auto* r = relay_of()) {
        r->on_closed(id);
      }
    };
    cb.on_stream_writable = [relay_of](std::int64_t id) {
      if (auto* r = relay_of()) {
        r->on_writable(id);
      }
    };

    quic::Conn::ServerConfig cfg;
    cfg.local = sock->local();
    cfg.remote = from;
    cfg.initial_packet = pkt;
    cfg.static_secret = reset_secret;
    cfg.idle_timeout = std::chrono::seconds(settings.idle_timeout_s);
    Entry e;
    e.session = sid;
    auto c = quic::Conn::server(shard.loop(), tls, cfg, std::move(cb));
    if (!c) {
      shard.counters().quic_ignored.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    quic::Conn* raw = c->get();
    *slot = raw;
    e.conn = std::move(*c);
    e.relay = std::make_unique<StreamRelay>(shard, [this, raw]() -> Session* {
      auto* en = entry(raw);
      return en == nullptr ? nullptr : en->bound;
    });
    e.relay->bind(std::make_unique<QuicPort>(*raw));
    for (const auto& k : raw->cids()) {
      by_cid[k] = raw;
    }
    conns.emplace(raw, std::move(e));
    shard.counters().quic_opened.fetch_add(1, std::memory_order_relaxed);
  }

  Entry* entry(quic::Conn* c) {
    auto it = conns.find(c);
    return it == conns.end() ? nullptr : &it->second;
  }

  bool on_request(quic::Conn* c, const quic::QuicRequest& r) {
    auto* e = entry(c);
    if (e == nullptr || r.path != quic::connect_ip_path) {
      return false;
    }
    Session* s = shard.find_session(e->session);
    auto raw = core::base64::decode(r.session);
    if (s == nullptr || !raw || raw->size() != core::auth::session_id_size + 32) {
      shard.log(Level::info, Event::quic_rejected, {{Field::reason, std::int64_t{1}}});
      return false;
    }
    const auto id = std::span<const std::uint8_t>(*raw).first(core::auth::session_id_size);
    const auto proof = std::span<const std::uint8_t>(*raw).subspan(core::auth::session_id_size);
    if (!core::crypto::equal(id, s->id) || !core::crypto::equal(core::auth::quic_session_proof(s->secret, s->id), proof)) {
      shard.log(Level::info, Event::quic_rejected, {{Field::reason, std::int64_t{2}}});
      return false;
    }
    if (s->quic != nullptr && s->quic != c) {
      if (auto* old = entry(s->quic)) {
        unbind(*old, false);
        old->conn->close();
      }
    }
    e->bound = s;
    s->quic = c;
    s->quic_pipe = std::make_unique<quic::QuicPipe>(*c);
    s->tunnel->set_pipe(s->quic_pipe.get());
    const core::capsule::AssignedAddress addr{0, core::capsule::IpAddress::v4(s->ip), 32};
    s->tunnel->send_address_assign(std::span(&addr, 1));
    s->tunnel->send_routes(shard.routes_for(*s));
    shard.transport_event(*s, core::transport::TransportEvent::quic_up);
    return true;
  }

  void on_closed(quic::Conn* c) {
    auto it = conns.find(c);
    if (it == conns.end()) {
      return;
    }
    unbind(it->second, true);
    std::erase_if(by_cid, [c](const auto& kv) { return kv.second == c; });
    conns.erase(it);
  }
};

QuicFront::QuicFront(Shard& shard, QuicSettings settings)
    : impl_(std::make_unique<Impl>(shard, std::move(settings))) {}

QuicFront::~QuicFront() = default;

core::Status QuicFront::listen() {
  auto tls = quic::TlsContext::server(impl_->settings.cert_file, impl_->settings.key_file);
  if (!tls) {
    return core::fail(tls.error());
  }
  impl_->tls = std::move(*tls);
  Impl* impl = impl_.get();
  auto s = core::UdpSocket::bind(impl->shard.loop(), to_address(impl->settings.listen),
                                 [impl](std::span<const std::uint8_t> pkt, const core::Address& from) {
                                   impl->on_recv(pkt, from);
                                 });
  if (!s) {
    return core::fail(s.error());
  }
  impl_->sock = std::move(*s);
  return {};
}

bool QuicFront::reload_certificate() {
  auto tls = quic::TlsContext::server(impl_->settings.cert_file, impl_->settings.key_file);
  if (!tls) {
    return false;
  }
  impl_->tls = std::move(*tls);
  return true;
}

std::optional<core::proto::UdpOffer> QuicFront::offer(const Session& s) {
  if (!impl_->sock) {
    return std::nullopt;
  }
  core::proto::UdpOffer o;
  if (impl_->settings.advertise.empty()) {
    o.endpoints.push_back({"", impl_->settings.listen.port});
  } else {
    for (const auto& a : impl_->settings.advertise) {
      o.endpoints.push_back({a.host, a.port});
    }
  }
  o.token_expiry = unix_now() + impl_->settings.token_lifetime_s;
  o.streams = impl_->shard.settings().streams.enabled;
  o.pin = impl_->settings.pin;
  o.quic_token = core::base64::encode(quic_token::mint(impl_->token_key, 0, s.id, o.token_expiry), true);
  return o;
}

void QuicFront::detach(Session& s) {
  if (s.quic == nullptr) {
    return;
  }
  if (auto* e = impl_->entry(s.quic)) {
    e->bound = nullptr;
    s.quic = nullptr;
    s.tunnel->set_pipe(s.ws_pipe.get());
    s.quic_pipe.reset();
    e->conn->close();
  }
}



}
