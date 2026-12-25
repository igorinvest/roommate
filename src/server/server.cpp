#include <algorithm>
#include <cerrno>

#include <unistd.h>

#include "server/login.hpp"
#include "server/fronts/quic_front.hpp"
#include "server/fronts/reality_front.hpp"
#include "server/fronts/websocket_front.hpp"
#include "core/base/crypto.hpp"
#include "core/wire/packet.hpp"
#include "core/wire/proto.hpp"
#include "core/base/text.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

namespace roommate::server {

using core::Errc;
using log::Event;
using core::fail;
using log::Field;
using log::Level;

IpSlice::IpSlice(core::Ipv4Prefix pool) : pool_(pool), used_(static_cast<std::size_t>(pool.size()), false) {
  used_[0] = true;
  used_[1] = true;
  used_.back() = true;
}

std::optional<core::Ipv4> IpSlice::take() {
  for (std::size_t n = 0; n < used_.size(); ++n) {
    const std::size_t i = (next_ + n) % used_.size();
    if (!used_[i]) {
      used_[i] = true;
      next_ = i + 1;
      return core::Ipv4{pool_.network().value + static_cast<std::uint32_t>(i)};
    }
  }
  return std::nullopt;
}

void IpSlice::give(core::Ipv4 ip) {
  if (pool_.contains(ip)) {
    const auto i = static_cast<std::size_t>(ip.value - pool_.network().value);
    if (i > 1 && i + 1 < used_.size()) {
      used_[i] = false;
    }
  }
}

Shard::Shard(ServerSettings settings, ServerHooks hooks, std::unique_ptr<core::Loop> loop)
    : settings_(std::move(settings)), hooks_(std::move(hooks)), loop_(std::move(loop)), slice_(settings_.pool) {
  logins_ = std::make_unique<Logins>(*this);
  prepare_policy();
  DnsProxySettings dns;
  dns.upstream = settings_.resolver ? settings_.resolver
                 : settings_.dns.empty() ? std::nullopt
                                         : std::optional<core::Ipv4>(settings_.dns.front());
  dns.gateway = slice_.gateway();
  dns.fake_range = settings_.fake_range;
  dns.timeout_ms = settings_.dns_timeout_ms;
  dns.fake_idle_s = settings_.fake_idle_s;
  dns_ = std::make_unique<DnsProxy>(
      *loop_, dns,
      [this](const core::auth::SessionId& id) -> std::optional<DnsClient> {
        Session* s = find_session(id);
        if (s == nullptr) {
          return std::nullopt;
        }
        return DnsClient{s->id, s->user_id, s->ip, &s->selection};
      },
      [this](core::Ipv4 client, std::span<const std::uint8_t> pkt) {
        auto it = by_ip_.find(client.value);
        if (pkt.empty() || it == by_ip_.end() || !it->second->tunnel->send_packet(pkt)) {
          dropped_.fetch_add(1, std::memory_order_relaxed);
        }
      });
  if (settings_.routes.empty()) {
    settings_.routes.push_back(core::capsule::IpRange{core::capsule::IpAddress::v4(core::Ipv4{0}),
                                                      core::capsule::IpAddress::v4(core::Ipv4{0xffffffffu}), 0});
  }
}

Shard::~Shard() {
  reality_.reset();
  quic_.reset();
  by_ip_.clear();
  websocket_.reset();
  close_tun();
}

void Shard::log(Level level, Event e, std::initializer_list<log::LogField> fields) {
  if (hooks_.log) {
    hooks_.log(level, e, std::span(fields.begin(), fields.size()));
  }
}

core::Status Shard::run() {
  TunRequest req{settings_.tun_name, core::Ipv4Prefix{slice_.gateway(), settings_.pool.len}, settings_.mtu, 0};
  auto fd = hooks_.net->open_tun(req);
  if (!fd) {
    log(Level::error, Event::setup_failed, {{Field::code, static_cast<std::int64_t>(fd.error())}});
    return fail(fd.error());
  }
  tun_fd_ = *fd;
  log(Level::info, Event::tun_opened,
      {{Field::name, std::string_view(settings_.tun_name)}, {Field::mtu, std::int64_t{settings_.mtu}}});
  auto poll = core::Poll::readable(*loop_, tun_fd_, [this](int status) { on_tun_readable(status); });
  if (!poll) {
    close_tun();
    return fail(poll.error());
  }
  tun_poll_ = std::move(*poll);

  if (auto s = start_listeners(); !s) {
    shut_down();
    return s;
  }
  if (settings_.routing == RoutingMode::listed) {
    sweep_ = std::make_unique<core::Timer>(*loop_);
    sweep_->start(std::chrono::minutes(10), std::chrono::minutes(10), [this] { dns_->sweep(); });
  }
  log(Level::info, Event::server_started, {{Field::shard, std::int64_t{0}}});
  loop_->run();
  shut_down();
  log(Level::info, Event::server_stopped, {});
  return {};
}

core::Status Shard::start_listeners() {
  struct Listener {
    bool wanted;
    std::uint16_t port;
    std::function<core::Status()> start;
  };
  const Listener listeners[] = {
      {settings_.websocket.has_value(), settings_.websocket ? settings_.websocket->listen.port : std::uint16_t{0},
       [this] {
         websocket_ = std::make_unique<WebSocketFront>(*this);
         return websocket_->listen();
       }},
      {settings_.quic.has_value(), settings_.quic ? settings_.quic->listen.port : std::uint16_t{0},
       [this] {
         quic_ = std::make_unique<QuicFront>(*this, *settings_.quic);
         return quic_->listen();
       }},
      {settings_.reality.has_value(), settings_.reality ? settings_.reality->listen.port : std::uint16_t{0},
       [this] {
         reality_ = std::make_unique<RealityFront>(*this, *settings_.reality);
         return reality_->listen();
       }},
  };
  for (const auto& l : listeners) {
    if (!l.wanted) {
      continue;
    }
    if (auto s = l.start(); !s) {
      log(Level::error, Event::setup_failed,
          {{Field::code, static_cast<std::int64_t>(s.error())}, {Field::port, std::int64_t{l.port}}});
      return s;
    }
  }
  return {};
}

void Shard::stop_listeners() {
  if (websocket_) {
    websocket_->close();
  }
  if (reality_) {
    reality_->close();
  }
  quic_.reset();
}

void Shard::shut_down() {
  sweep_.reset();
  dns_->cancel();
  stop_listeners();
  by_ip_.clear();
  tun_poll_.reset();
  loop_->run_once();
  websocket_.reset();
  close_tun();
}

void Shard::stop() { loop_->stop(); }

ServerStats Shard::stats() const {
  ServerStats s;
  s.tun_packets_in = tun_in_.load();
  s.tun_bytes_in = tun_in_bytes_.load();
  s.tun_packets_out = tun_out_.load();
  s.tun_bytes_out = tun_out_bytes_.load();
  s.dropped = dropped_.load();
  s.sessions = sessions_.load();
  s.logins_ok = logins_ok_.load();
  s.logins_rejected = logins_rejected_.load();
  s.dropped_policy = dropped_policy_.load();
  const auto& dns = dns_->counters();
  s.dns_queries = dns.queries.load();
  s.dns_refused = dns.refused.load();
  s.dns_failed = dns.failed.load();
  s.fake_ips = dns.fake_ips.load();
  s.shaping_bytes = shaping_bytes_.load();
  s.shaping_padding = shaping_padding_.load();
  s.streams = streams_.load();
  s.streams_refused = streams_refused_.load();
  s.streams_open = streams_open_.load();
  s.quic_connections = counters_.quic_opened.load();
  s.quic_ignored = counters_.quic_ignored.load();
  s.reality_accepted = counters_.reality_accepted.load();
  s.reality_relayed = counters_.reality_relayed.load();
  return s;
}

Session* Shard::find_session(const core::auth::SessionId& id) {
  for (auto& [ip, s] : by_ip_) {
    if (s->id == id) {
      return s.get();
    }
  }
  return nullptr;
}

std::optional<core::proto::UdpOffer> Shard::udp_offer(const Session& s) {
  if (!quic_) {
    return std::nullopt;
  }
  return quic_->offer(s);
}

void Shard::count_login(bool ok) { (ok ? logins_ok_ : logins_rejected_).fetch_add(1, std::memory_order_relaxed); }

Session* Shard::open_session(const UserRecord& user) {
  auto ip = slice_.take();
  if (!ip) {
    log(Level::warn, Event::pool_exhausted, {});
    return nullptr;
  }
  auto s = std::make_unique<Session>();
  core::crypto::random_bytes(s->id);
  s->user_id = user.user_id;
  s->secret = user.secret;
  s->ip = *ip;
  Session* raw = s.get();
  s->tunnel = std::make_unique<core::Tunnel>(
      core::TunnelCallbacks{[this, raw](std::span<const std::uint8_t> p) { from_client(*raw, p); }, nullptr, nullptr},
      hooks_.shaping ? hooks_.shaping() : core::make_shaping_off());
  by_ip_[ip->value] = std::move(s);
  sessions_.store(by_ip_.size(), std::memory_order_relaxed);
  log(Level::info, Event::session_started, {{Field::name, std::string_view(raw->user_id)}});
  return raw;
}

void Shard::close_session(Session* s) {
  if (s == nullptr) {
    return;
  }
  auto it = by_ip_.find(s->ip.value);
  if (it == by_ip_.end() || it->second.get() != s) {
    return;
  }
  auto& ended = ended_[s->user_id];
  ended.user_id = s->user_id;
  ended.up += s->tunnel->stats().bytes_in + s->stream_up;
  ended.down += s->tunnel->stats().bytes_out + s->stream_down;
  const auto shaped = s->tunnel->shaping_counters();
  shaping_bytes_.fetch_add(shaped.bytes, std::memory_order_relaxed);
  shaping_padding_.fetch_add(shaped.padding, std::memory_order_relaxed);
  log(Level::info, Event::session_ended,
      {{Field::name, std::string_view(s->user_id)},
       {Field::bytes, static_cast<std::int64_t>(s->tunnel->stats().bytes_out)},
       {Field::padding, static_cast<std::int64_t>(shaped.padding)}});
  if (quic_) {
    quic_->detach(*s);
  }
  slice_.give(s->ip);
  by_ip_.erase(it);
  sessions_.store(by_ip_.size(), std::memory_order_relaxed);
}

Session* Shard::resume_session(const UserRecord& user, const core::auth::SessionId& id) {
  Session* s = find_session(id);
  if (s == nullptr || s->user_id != user.user_id) {
    return nullptr;
  }
  s->secret = user.secret;
  log(Level::info, Event::session_resumed, {{Field::name, std::string_view(s->user_id)}});
  return s;
}

core::transport::TransportConfig Shard::transport_config() const {
  core::transport::TransportConfig c;
  c.quic_enabled = quic_ != nullptr;
  if (settings_.quic) {
    c.retry_min = std::chrono::seconds(settings_.quic->retry_min_s);
    c.retry_max = std::chrono::seconds(settings_.quic->retry_max_s);
    c.probe_timeout = std::chrono::seconds(settings_.quic->probe_timeout_s);
  }
  return c;
}

void Shard::attach_ws(Session& s, std::unique_ptr<core::Pipe> pipe,
                      std::function<void(const core::proto::Message&)> control, bool resumed,
                      bool can_use_quic) {
  if (s.expiry) {
    s.expiry->stop();
  }
  s.detached = false;
  s.control = std::move(control);
  s.ws_pipe = std::move(pipe);
  if (!s.wake) {
    s.wake = std::make_unique<core::Timer>(*loop_);
  }
  const auto now = loop_->now();
  if (!resumed || !can_use_quic || !s.machine || s.machine->state() != core::transport::TransportState::quic_active) {
    s.tunnel->set_pipe(s.ws_pipe.get());
    if (s.quic != nullptr && quic_) {
      quic_->detach(s);
      s.tunnel->set_pipe(s.ws_pipe.get());
    }
    auto config = transport_config();
    config.quic_enabled = config.quic_enabled && can_use_quic;
    s.machine = std::make_unique<core::transport::TransportMachine>(core::transport::Role::server, config, now);
    apply(s, s.machine->start(now));
  }
}

void Shard::detach_ws(Session& s) {
  s.control = nullptr;
  if (s.tunnel->pipe() == s.ws_pipe.get()) {
    s.tunnel->set_pipe(nullptr);
  }
  s.ws_pipe.reset();
  s.detached = true;
  if (s.wake) {
    s.wake->stop();
  }
  if (!s.expiry) {
    s.expiry = std::make_unique<core::Timer>(*loop_);
  }
  const auto id = s.id;
  s.expiry->start(std::chrono::seconds(settings_.resume_window_s), [this, id] {
    loop_->post([this, id] {
      if (Session* found = find_session(id); found != nullptr && found->detached) {
        close_session(found);
      }
    });
  });
}

void Shard::transport_event(Session& s, core::transport::TransportEvent e) {
  if (!s.machine) {
    return;
  }
  apply(s, s.machine->on(e, loop_->now()));
}

void Shard::apply(Session& s, const core::transport::Actions& a) {
  if (a.abort_probe && quic_) {
    quic_->detach(s);
  }
  if (a.use == core::transport::Use::quic && s.quic_pipe) {
    s.tunnel->set_pipe(s.quic_pipe.get());
  } else {
    s.tunnel->set_pipe(s.ws_pipe.get());
  }
  if (a.switched) {
    log(Level::info, Event::transport_switched,
        {{Field::transport, static_cast<std::int64_t>(a.use)}});
  }
  if (a.announce_ws && s.control) {
    s.control(core::proto::to_ws(core::proto::SwitchReason::fallback));
  }
  if (a.send_offer && s.control) {
    if (auto o = udp_offer(s)) {
      s.control(*o);
    }
  }
  if (s.wake) {
    if (a.wake_at) {
      const auto now = loop_->now();
      const auto delay = *a.wake_at > now ? *a.wake_at - now : std::chrono::milliseconds{0};
      Session* raw = &s;
      s.wake->start(delay, [this, raw] { transport_event(*raw, core::transport::TransportEvent::tick); });
    } else {
      s.wake->stop();
    }
  }
}

void Shard::prepare_policy() {
  std::shared_ptr<const Catalog> catalog;
  if (hooks_.policy) {
    catalog = hooks_.policy->catalog();
  }
  std::vector<std::string> rejected;
  catalog_ = std::make_shared<const CatalogIndex>(CatalogIndex::build(catalog.get(), &rejected));
  for (const auto& id : rejected) {
    log(Level::warn, Event::policy_prefix_rejected, {{Field::name, std::string_view(id)}});
  }
}

std::vector<core::capsule::IpRange> Shard::routes_for(const Session& s) const {
  if (settings_.routing == RoutingMode::full) {
    return settings_.routes;
  }
  return catalog_->routes(s.selection, settings_.fake_range, slice_.gateway());
}

std::vector<core::Ipv4> Shard::dns_for() const {
  if (settings_.routing == RoutingMode::listed) {
    return {slice_.gateway()};
  }
  return settings_.dns;
}

std::optional<core::proto::RouteCatalog> Shard::catalog_announcement() const {
  if (settings_.routing != RoutingMode::listed) {
    return std::nullopt;
  }
  return core::proto::RouteCatalog{catalog_->version(), catalog_->sha256()};
}

std::optional<core::proto::CatalogReply> Shard::catalog_for(const std::string& version) const {
  if (settings_.routing != RoutingMode::listed || catalog_->version() != version) {
    return std::nullopt;
  }
  return catalog_->wire();
}

void Shard::select(Session& s, const std::vector<std::string>& services) {
  if (settings_.routing != RoutingMode::listed) {
    return;
  }
  catalog_->choose(s.selection, services);
  s.tunnel->send_routes(routes_for(s));
}

void Shard::reload_certificates() {
  loop_->post([this] {
    if (websocket_ && settings_.websocket->tls) {
      const bool ok = websocket_->reload_certificate();
      log(ok ? Level::info : Level::error, ok ? Event::certificate_reloaded : Event::certificate_reload_failed, {});
    }
    if (quic_) {
      const bool ok = quic_->reload_certificate();
      log(ok ? Level::info : Level::error, ok ? Event::certificate_reloaded : Event::certificate_reload_failed,
          {{Field::port, std::int64_t{settings_.quic->listen.port}}});
    }
  });
}

void Shard::users_changed(std::function<void(std::size_t)> done) {
  loop_->post([this, done = std::move(done)] {
    std::vector<Session*> gone;
    for (auto& [ip, s] : by_ip_) {
      if (!hooks_.auth->active(s->user_id)) {
        gone.push_back(s.get());
      }
    }
    for (Session* s : gone) {
      log(Level::info, Event::session_revoked, {{Field::name, std::string_view(s->user_id)}});
      logins_->revoke(*s);
      close_session(s);
    }
    if (done) {
      done(gone.size());
    }
  });
}

void Shard::traffic(std::function<void(std::vector<UserTraffic>)> done) {
  loop_->post([this, done = std::move(done)] {
    auto all = ended_;
    for (const auto& [ip, s] : by_ip_) {
      auto& t = all[s->user_id];
      t.user_id = s->user_id;
      t.up += s->tunnel->stats().bytes_in + s->stream_up;
      t.down += s->tunnel->stats().bytes_out + s->stream_down;
      t.connected += s->detached ? 0 : 1;
    }
    std::vector<UserTraffic> out;
    out.reserve(all.size());
    for (auto& [user, t] : all) {
      out.push_back(std::move(t));
    }
    done(std::move(out));
  });
}

void Shard::policy_changed() {
  loop_->post([this] {
    prepare_policy();
    if (settings_.routing != RoutingMode::listed) {
      return;
    }
    for (auto& [ip, s] : by_ip_) {
      catalog_->update(s->selection);
      s->tunnel->send_routes(routes_for(*s));
      if (s->control) {
        s->control(*catalog_announcement());
      }
    }
  });
}

void Shard::from_client(Session& s, std::span<const std::uint8_t> pkt) {
  auto src = core::packet::src_v4(pkt);
  if (!src || *src != s.ip || tun_fd_ < 0) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (settings_.routing == RoutingMode::listed) {
    auto dst = core::packet::dst_v4(pkt);
    if (dst && *dst == slice_.gateway()) {
      auto u = core::packet::udp_v4(pkt);
      if (u && u->dst_port == 53) {
        dns_->query(DnsClient{s.id, s.user_id, s.ip, &s.selection}, *u);
      } else {
        dropped_policy_.fetch_add(1, std::memory_order_relaxed);
      }
      return;
    }
    if (dst && settings_.fake_range.contains(*dst)) {
      auto hit = dns_->real_for(s.user_id, *dst);
      if (!hit || !CatalogIndex::selects(s.selection, *hit->service) ||
          pkt.size() > wbuf_.size()) {
        dropped_policy_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      std::copy(pkt.begin(), pkt.end(), wbuf_.begin());
      const auto out = std::span<std::uint8_t>(wbuf_.data(), pkt.size());
      core::packet::set_dst_v4(out, hit->real);
      pkt = out;
    } else if (!dst || !s.selection.allowed.contains(*dst)) {
      dropped_policy_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  }
  if (!packet_open(settings_.ports, settings_.dns, pkt)) {
    dropped_policy_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  auto n = ::write(tun_fd_, pkt.data(), pkt.size());
  if (n < 0) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  tun_out_.fetch_add(1, std::memory_order_relaxed);
  tun_out_bytes_.fetch_add(pkt.size(), std::memory_order_relaxed);
}

void Shard::on_tun_readable(int status) {
  if (status < 0) {
    log(Level::warn, Event::tun_read_error, {{Field::code, std::int64_t{status}}});
    return;
  }
  for (int i = 0; i < 64; ++i) {
    auto n = ::read(tun_fd_, buf_.data(), buf_.size());
    if (n <= 0) {
      if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        log(Level::warn, Event::tun_read_error, {{Field::code, std::int64_t{errno}}});
      }
      return;
    }
    const auto pkt = std::span<std::uint8_t>(buf_.data(), static_cast<std::size_t>(n));
    tun_in_.fetch_add(1, std::memory_order_relaxed);
    tun_in_bytes_.fetch_add(pkt.size(), std::memory_order_relaxed);
    auto dst = core::packet::dst_v4(pkt);
    auto it = dst ? by_ip_.find(dst->value) : by_ip_.end();
    if (it != by_ip_.end() && settings_.routing == RoutingMode::listed && dns_->has_fakes()) {
      auto src = core::packet::src_v4(pkt);
      if (src && !it->second->selection.allowed.contains(*src)) {
        if (auto fake = dns_->fake_for(it->second->user_id, *src)) {
          core::packet::set_src_v4(pkt, *fake);
        }
      }
    }
    if (it == by_ip_.end() || !it->second->tunnel->send_packet(pkt)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

bool Shard::own_address(core::Ipv4 a) {
  const auto now = loop_->now();
  if (own_at_.count() < 0 || now - own_at_ > std::chrono::seconds(30)) {
    own_at_ = now;
    own_.clear();
    uv_interface_address_t* ifs = nullptr;
    int n = 0;
    if (uv_interface_addresses(&ifs, &n) == 0) {
      for (int i = 0; i < n; ++i) {
        if (ifs[i].address.address4.sin_family == AF_INET) {
          own_.push_back(core::Ipv4{ntohl(ifs[i].address.address4.sin_addr.s_addr)});
        }
      }
      uv_free_interface_addresses(ifs, n);
    }
  }
  return std::find(own_.begin(), own_.end(), a) != own_.end();
}

StreamRefusal Shard::stream_target(Session& s, core::Endpoint& dst) {
  if (settings_.routing == RoutingMode::listed) {
    if (settings_.fake_range.contains(dst.addr)) {
      auto hit = dns_->real_for(s.user_id, dst.addr);
      if (!hit || !CatalogIndex::selects(s.selection, *hit->service)) {
        return StreamRefusal::policy;
      }
      dst.addr = hit->real;
    } else if (!s.selection.allowed.contains(dst.addr)) {
      return StreamRefusal::policy;
    }
  }
  if (special_v4(dst.addr)) {
    return StreamRefusal::special;
  }
  if (settings_.pool.contains(dst.addr) || settings_.fake_range.contains(dst.addr)) {
    return StreamRefusal::pool;
  }
  if (own_address(dst.addr)) {
    return StreamRefusal::own;
  }
  if (!port_open(settings_.ports, settings_.dns, dst)) {
    return StreamRefusal::port;
  }
  return StreamRefusal::none;
}

void Shard::stream_refused(StreamRefusal why) {
  streams_refused_.fetch_add(1, std::memory_order_relaxed);
  log(Level::debug, Event::stream_refused, {{Field::reason, static_cast<std::int64_t>(why)}});
}

void Shard::close_tun() {
  if (tun_fd_ >= 0) {
    hooks_.net->close_tun(tun_fd_);
    tun_fd_ = -1;
  }
}

namespace {

class ServerImpl final : public Server {
public:
  explicit ServerImpl(std::unique_ptr<Shard> shard) : shard_(std::move(shard)) {}
  core::Status run() override { return shard_->run(); }
  void stop() override { shard_->stop(); }
  ServerStats stats() const override { return shard_->stats(); }
  void policy_changed() override { shard_->policy_changed(); }
  void reload_certificates() override { shard_->reload_certificates(); }
  void users_changed(std::function<void(std::size_t)> done) override { shard_->users_changed(std::move(done)); }
  void traffic(std::function<void(std::vector<UserTraffic>)> done) override { shard_->traffic(std::move(done)); }

private:
  std::unique_ptr<Shard> shard_;
};

}

std::optional<SettingsProblem> check(const ServerSettings& settings) {
  if (settings.tun_name.empty() || settings.tun_name.size() > 15) {
    return SettingsProblem::tun_name;
  }
  if (settings.pool.len < 8 || settings.pool.len > 30) {
    return SettingsProblem::pool;
  }
  if (settings.mtu < 576 || settings.mtu > 9000) {
    return SettingsProblem::mtu;
  }
  if (settings.websocket) {
    const auto& ws = *settings.websocket;
    if (ws.path.empty() || ws.path[0] != '/') {
      return SettingsProblem::websocket_path;
    }
    if (ws.tls && !ws.unix_path.empty()) {
      return SettingsProblem::websocket_tls_on_unix_socket;
    }
    if (settings.reality && ws.unix_path.empty() && ws.listen.port == settings.reality->listen.port &&
        (ws.listen.addr.value == 0 || settings.reality->listen.addr.value == 0 ||
         ws.listen.addr.value == settings.reality->listen.addr.value)) {
      return SettingsProblem::websocket_and_reality_share_a_port;
    }
  }
  if (settings.fake_range.len < 8 || settings.fake_range.len > 24) {
    return SettingsProblem::fake_range;
  }
  if (settings.fake_range.contains(settings.pool.network()) || settings.pool.contains(settings.fake_range.network())) {
    return SettingsProblem::fake_range_overlaps_pool;
  }
  if (!settings.websocket && !settings.reality) {
    return SettingsProblem::no_way_in;
  }
  return std::nullopt;
}

core::Result<std::unique_ptr<Server>> Server::create(ServerSettings settings, ServerHooks hooks) {
  if (!hooks.net || !hooks.auth || check(settings)) {
    return fail(Errc::invalid_argument);
  }
  auto loop = core::Loop::create();
  if (!loop) {
    return fail(loop.error());
  }
  return std::unique_ptr<Server>(
      new ServerImpl(std::make_unique<Shard>(std::move(settings), std::move(hooks), std::move(*loop))));
}

}
