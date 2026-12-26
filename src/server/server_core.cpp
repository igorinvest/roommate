#include "server/server_core.hpp"

#include "server/fronts/quic_front.hpp"
#include "server/fronts/reality_front.hpp"
#include "server/fronts/relay_front.hpp"
#include "server/fronts/websocket_front.hpp"
#include "server/sessions/logins.hpp"

namespace roommate::server {

using core::Errc;
using core::fail;
using log::Event;
using log::Field;
using log::Level;

namespace {

constexpr std::chrono::minutes sweep_every{10};

// The DNS server that the server itself asks.
std::optional<core::Ipv4> upstream(const ServerSettings& settings) {
  if (settings.resolver || settings.dns.empty()) {
    return settings.resolver;
  }
  return settings.dns.front();
}

std::optional<core::Endpoint> resolver_address(const ServerSettings& settings) {
  const auto server = upstream(settings);
  return server ? std::optional(core::Endpoint{*server, 53}) : std::nullopt;
}

DnsProxySettings dns_settings(const ServerSettings& settings) {
  DnsProxySettings dns;
  dns.upstream = upstream(settings);
  dns.gateway = settings.gateway();
  dns.fake_range = settings.fake_range;
  if (settings.ipv6) {
    dns.fake_range6 = fake_range6;
  }
  dns.timeout_ms = settings.dns_timeout_ms;
  dns.fake_idle_s = settings.fake_idle_s;
  return dns;
}

ServerSettings with_routes(ServerSettings settings) {
  if (settings.routes.empty()) {
    settings.routes.push_back({core::Ipv4{0}, core::Ipv4{0xffffffffu}, 0});
  }
  return settings;
}

}

ServerCore::ServerCore(ServerSettings settings, ServerHooks hooks, std::unique_ptr<core::Loop> loop)
    : settings_(with_routes(std::move(settings))),
      hooks_(std::move(hooks)),
      loop_(std::move(loop)),
      sessions_(settings_, counters_, hooks_.shaping,
                {.on_packet = [this](Session& s, std::span<const std::uint8_t> p) { packets_.from_client(s, p); },
                 .on_close =
                     [this](Session& s) {
                       if (quic_) {
                         quic_->detach(s);
                       }
                     },
                 .log = [this](Level level, Event e,
                               std::initializer_list<log::LogField> fields) { log(level, e, fields); }}),
      dns_(
          *loop_, dns_settings(settings_),
          [this](const core::auth::SessionId& id) -> std::optional<DnsClient> {
            Session* s = sessions_.find(id);
            if (s == nullptr) {
              return std::nullopt;
            }
            return DnsClient{s->id, s->user_id, s->ip, &s->selection, s->ipv6};
          },
          [this](core::Ipv4 client, std::span<const std::uint8_t> pkt) { packets_.to_client(client, pkt); }),
      resolver_(*loop_, resolver_address(settings_), std::chrono::milliseconds(settings_.dns_timeout_ms)),
      routing_(settings_),
      rules_(settings_, *loop_, dns_),
      packets_(*this),
      transports_(*this),
      logins_(std::make_unique<Logins>(*this)),
      relay_users_(*hooks_.auth, routing_) {
  load_catalog();
}

// The listeners end their connections here, while the sessions and the loop are still there.
ServerCore::~ServerCore() {
  relay_.reset();
  reality_.reset();
  quic_.reset();
  sessions_.clear();
  websocket_.reset();
}

void ServerCore::log(Level level, Event e, std::initializer_list<log::LogField> fields) {
  if (hooks_.log) {
    hooks_.log(level, e, std::span(fields.begin(), fields.size()));
  }
}

core::Status ServerCore::run() {
  if (auto s = packets_.open(); !s) {
    return s;
  }
  if (auto s = start_listeners(); !s) {
    shut_down();
    return s;
  }
  if (routing_.listed()) {
    sweep_ = std::make_unique<core::Timer>(*loop_);
    sweep_->start(sweep_every, sweep_every, [this] { dns_.sweep(); });
  }
  log(Level::info, Event::server_started, {});
  loop_->run();
  shut_down();
  log(Level::info, Event::server_stopped, {});
  return {};
}

void ServerCore::stop() { loop_->stop(); }

core::Status ServerCore::started(const core::Status& s, std::uint16_t port) {
  if (!s) {
    log(Level::error, Event::setup_failed, {{Field::code, s.error()}, {Field::port, port}});
  }
  return s;
}

// WebSocket and the relay, which share the HTTPS port when WebSocket has no web server in front.
core::Status ServerCore::start_https() {
  if (settings_.websocket) {
    websocket_ = std::make_unique<WebSocketFront>(*this);
    if (auto s = started(websocket_->listen(), settings_.websocket->listen.port); !s) {
      return s;
    }
  }
  if (settings_.relay) {
    const bool shared = settings_.websocket && settings_.websocket->tls;
    relay_ = std::make_unique<RelayFront>(
        *this, *settings_.relay, shared ? [this](int fd) { websocket_->take(fd); } : std::function<void(int)>());
    return started(relay_->listen(), settings_.relay->listen.port);
  }
  return {};
}

core::Status ServerCore::start_listeners() {
  if (auto s = start_https(); !s) {
    if (!settings_.reality) {
      return s;
    }
    // Another program has the port. Clients of REALITY are not to suffer for it; the others are told of no way in
    // that does not work.
    relay_.reset();
    websocket_.reset();
    settings_.relay.reset();
    settings_.websocket.reset();
    settings_.quic.reset();
    if (settings_.ways) {
      settings_.ways->websocket.reset();
    }
  }
  if (settings_.quic) {
    quic_ = std::make_unique<QuicFront>(*this, *settings_.quic);
    if (auto s = started(quic_->listen(), settings_.quic->listen.port); !s) {
      return s;
    }
  }
  if (settings_.reality) {
    reality_ = std::make_unique<RealityFront>(*this, *settings_.reality);
    if (auto s = started(reality_->listen(), settings_.reality->listen.port); !s) {
      return s;
    }
  }
  return {};
}

void ServerCore::stop_listeners() {
  if (relay_) {
    relay_->close();
  }
  if (websocket_) {
    websocket_->close();
  }
  if (reality_) {
    reality_->close();
  }
  quic_.reset();
}

void ServerCore::shut_down() {
  sweep_.reset();
  dns_.cancel();
  resolver_.cancel();
  stop_listeners();
  sessions_.clear();
  packets_.stop_reading();
  loop_->run_once();
  websocket_.reset();
  packets_.close();
}

ServerStats ServerCore::stats() const { return counters_.read(dns_.counters()); }

void ServerCore::load_catalog() {
  for (const auto& id : routing_.load(hooks_.policy.get())) {
    log(Level::warn, Event::policy_prefix_rejected, {{Field::name, id}});
  }
}

void ServerCore::send_network(Session& s) {
  std::vector<core::capsule::AssignedAddress> addresses{{0, s.ip, 32}};
  if (s.ipv6) {
    addresses.push_back({0, address6(s.ip), 128});
  }
  s.tunnel->send_address_assign(addresses);
  s.tunnel->send_routes(routing_.routes(s.selection, s.ipv6));
}

void ServerCore::policy_changed() {
  loop_->post([this] {
    load_catalog();
    if (!routing_.listed()) {
      return;
    }
    relay_users_.catalog_changed();
    for (Session* s : sessions_.all()) {
      routing_.update(s->selection);
      s->tunnel->send_routes(routing_.routes(s->selection, s->ipv6));
      if (s->control) {
        s->control(*routing_.announcement());
      }
    }
  });
}

void ServerCore::reload_certificates() {
  loop_->post([this] {
    if (websocket_ && settings_.websocket->tls) {
      log_reload(websocket_->reload_certificate(), {});
    }
    if (relay_) {
      log_reload(relay_->reload_certificate(), {{Field::port, settings_.relay->listen.port}});
    }
    if (quic_) {
      log_reload(quic_->reload_certificate(), {{Field::port, settings_.quic->listen.port}});
    }
  });
}

void ServerCore::log_reload(bool ok, std::initializer_list<log::LogField> fields) {
  if (ok) {
    log(Level::info, Event::certificate_reloaded, fields);
  } else {
    log(Level::error, Event::certificate_reload_failed, fields);
  }
}

void ServerCore::users_changed(std::function<void(std::size_t)> done) {
  loop_->post([this, done = std::move(done)] {
    std::size_t closed = relay_ ? relay_->users_changed() : 0;
    for (Session* s : sessions_.all()) {
      if (hooks_.auth->active(s->user_id)) {
        continue;
      }
      log(Level::info, Event::session_revoked, {{Field::name, s->user_id}});
      logins_->revoke(*s);
      sessions_.close(*s);
      ++closed;
    }
    if (done) {
      done(closed);
    }
  });
}

void ServerCore::traffic(std::function<void(std::vector<UserTraffic>)> done) {
  loop_->post([this, done = std::move(done)] {
    auto users = sessions_.traffic();
    relay_users_.add_traffic(users);
    done(std::move(users));
  });
}

core::Result<std::unique_ptr<Server>> Server::create(ServerSettings settings, ServerHooks hooks) {
  if (!hooks.net || !hooks.auth || check(settings)) {
    return fail(Errc::invalid_argument);
  }
  auto loop = core::Loop::create();
  if (!loop) {
    return fail(loop.error());
  }
  return std::make_unique<ServerCore>(std::move(settings), std::move(hooks), std::move(*loop));
}

}
