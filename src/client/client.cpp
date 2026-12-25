#include "client/client.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <map>
#include <optional>

#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "core/wire/auth.hpp"
#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "core/io/loop.hpp"
#include "core/io/poll.hpp"
#include "core/wire/proto.hpp"
#include "core/quic/quic.hpp"
#include "core/base/text.hpp"
#include "core/transport/transport.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/io/udp.hpp"
#include "client/dns/dns_relay.hpp"
#include "client/streams/flow_bridge.hpp"
#include "client/connection/quic_path.hpp"
#include "client/streams/stream_routing.hpp"
#include "client/connection/ws_client.hpp"

namespace roommate::client {

using core::Errc;

using log::Event;
using log::Field;
using log::Level;
namespace proto = core::proto;
using namespace std::chrono_literals;

namespace {

std::optional<core::Ipv4> resolve(const std::string& host) {
  if (auto ip = core::Ipv4::parse(host)) {
    return ip;
  }
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) {
    return std::nullopt;
  }
  auto* sa = reinterpret_cast<sockaddr_in*>(res->ai_addr);
  core::Ipv4 ip{ntohl(sa->sin_addr.s_addr)};
  freeaddrinfo(res);
  return ip;
}

class ClientImpl final : public Client {
public:
  ClientImpl(ClientSettings s, Platform p, ClientCallbacks cb, std::shared_ptr<core::TrafficShaping> shaping,
             std::unique_ptr<core::Loop> loop)
      : settings_(std::move(s)), platform_(std::move(p)), cb_(std::move(cb)), loop_(std::move(loop)),
        tunnel_(core::TunnelCallbacks{[this](std::span<const std::uint8_t> pkt) { to_tun(pkt); },
                                      [this](std::vector<core::capsule::AssignedAddress> a) { on_address(a); },
                                      [this](std::vector<core::capsule::IpRange> r) { on_routes(std::move(r)); }},
                std::move(shaping)),
        keepalive_(*loop_), retry_(*loop_), wake_(*loop_), stats_timer_(*loop_), limit_(*loop_),
        machine_(core::transport::Role::client, machine_config(), std::chrono::milliseconds{0}),
        streams_(
            *loop_, [this](std::span<const std::uint8_t> pkt) { to_tun(pkt); },
            [this](Errc e) { log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(e)}}); }),
        quic_(*loop_, protector(),
              QuicPath::Callbacks{[this] { transport_event(core::transport::TransportEvent::quic_up); },
                                  [this] { on_quic_closed(); },
                                  [this](core::capsule::View v) { (void)tunnel_.on_capsule(v); },
                                  [this](std::span<const std::uint8_t> d) { (void)tunnel_.on_datagram(d); },
                                  [this](Errc e) {
                                    log(Level::warn, Event::client_transport,
                                        {{Field::code, static_cast<std::int64_t>(e)}});
                                  }},
              QuicPath::StreamCallbacks{
                  [this](std::int64_t id, int status) { streams_.quic_response(id, status); },
                  [this](std::int64_t id, std::span<const std::uint8_t> d) { streams_.quic_data(id, d); },
                  [this](std::int64_t id) { streams_.quic_fin(id); },
                  [this](std::int64_t id) { streams_.quic_closed(id); },
                  [this](std::int64_t id) { streams_.quic_writable(id); },
                  [this] { streams_.drop_quic(); }}),
        relay_(*loop_, DnsRelay::Hooks{protector(), [this] { return phase_ == Phase::tunnel && tunnel_.pipe() != nullptr; },
                                       [this](std::span<const std::uint8_t> p) { return tunnel_.send_packet(p); },
                                       [this](std::span<const std::uint8_t> p) { write_tun(p); }}) {}

  ~ClientImpl() override { shutdown(); }

  core::Status run() override {
    auto ip = resolve(settings_.server);
    if (!ip) {
      log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(Errc::socket)}});
      return core::fail(Errc::socket);
    }
    server_ip_ = *ip;
    if (platform_.protect) {
      if (auto st = platform_.protect->protect_endpoint(server_ip_); !st) {
        log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(st.error())}});
        return st;
      }
    }
    if (platform_.watch) {
      (void)platform_.watch->start(*loop_, [this] { on_network_change(); });
    }
    loop_->post([this] { connect(); });
    arm_stats();
    if (settings_.time_limit_s != 0) {
      limit_.start(std::chrono::seconds{settings_.time_limit_s}, [this] { finish(Errc::gave_up); });
    }
    loop_->run();
    shutdown();
    if (result_ != Errc::ok) {
      return core::fail(result_);
    }
    return {};
  }

  void select(std::vector<std::string> services) override {
    loop_->post([this, services = std::move(services)]() mutable {
      settings_.services = std::move(services);
      relay_.set_names(chosen_names(catalog_, settings_.services));
      if (phase_ == Phase::tunnel && settings_.routing == Routing::listed) {
        send(proto::RouteSelect{settings_.services});
      }
    });
  }

  void stop() override {
    loop_->post([this] {
      stopping_ = true;
      finish(Errc::ok);
    });
  }

private:
  enum class Phase : std::uint8_t { idle, await_challenge, await_session, tunnel };

  std::function<void(int)> protector() const {
    if (!platform_.protect) {
      return nullptr;
    }
    auto p = platform_.protect;
    return [p](int fd) { p->protect_socket(fd); };
  }

  void log(Level l, Event e, std::initializer_list<log::LogField> f) {
    if (cb_.log) {
      cb_.log(l, e, std::span(f.begin(), f.size()));
    }
  }

  void status(ClientState s, Errc err = Errc::ok) {
    if (cb_.on_status) {
      StatusInfo i;
      i.state = s;
      i.address = address_.value_or(core::Ipv4{});
      i.transport = transport_;
      i.error = err;
      if (s == ClientState::reconnecting) {
        i.closed = closed_;
        i.closed_detail = closed_detail_;
        i.attempt = attempt_;
      }
      cb_.on_status(i);
    }
  }

  void connect() {
    phase_ = Phase::idle;
    if (!tun_up_) {
      address_.reset();
      routes_.reset();
    }
    status(attempt_ == 0 ? ClientState::connecting : ClientState::reconnecting);
    log(Level::info, Event::client_connecting, {{Field::attempt, std::int64_t{attempt_}}});
    WsTarget t;
    t.host = settings_.server;
    t.sni = settings_.sni.empty() ? settings_.server : settings_.sni;
    t.path = settings_.path;
    t.port = settings_.port;
    t.ca_file = settings_.ca_file;
    t.pin = settings_.pin;
    t.tls = settings_.tls;
    if (settings_.reality) {
      t.reality = RealityTarget{settings_.reality->public_key, settings_.reality->short_id,
                                settings_.reality->control_type};
    }
    ws_ = std::make_unique<WsClient>(
        *loop_, t,
        WsClient::Callbacks{[this] { on_open(); }, [this](std::string_view m) { on_text(m); },
                            [this](std::span<const std::uint8_t> b) { on_binary(b); },
                            [this](WsClose why, int detail) { on_ws_closed(why, detail); }},
        protector());
    ws_->set_stream_padding(
        [this](std::size_t index, std::size_t n) { return tunnel_.shaping().stream_padding(index, n); },
        settings_.padding_type);
    if (!ws_->connect(server_ip_)) {
      closed_ = WsClose::connect_failed;
      closed_detail_ = 0;
      schedule_reconnect();
    }
  }

  void send(const proto::Message& m) {
    if (ws_) {
      ws_->send_text(proto::encode(m));
    }
  }

  core::transport::TransportConfig machine_config() const {
    core::transport::TransportConfig c;
    c.quic_enabled = settings_.quic;
    return c;
  }

  void on_open() {
    phase_ = Phase::await_challenge;
    std::optional<std::string> resume;
    if (!session_id_.empty()) {
      resume = core::base64::encode(session_id_, true);
    }
    send(proto::Connect{settings_.token, resume});
  }

  void transport_event(core::transport::TransportEvent e) { apply(machine_.on(e, loop_->now())); }

  void apply(const core::transport::Actions& a) {
    if (a.abort_probe) {
      quic_.close();
    }
    if (a.use == core::transport::Use::quic && quic_.pipe() != nullptr) {
      tunnel_.set_pipe(quic_.pipe());
      transport_ = core::transport::Use::quic;
    } else {
      tunnel_.set_pipe(pipe_.get());
      transport_ = core::transport::Use::ws;
    }
    if (a.switched) {
      log(Level::info, Event::client_transport, {{Field::transport, static_cast<std::int64_t>(transport_)}});
      if (tun_up_ && !stopping_) {
        status(ClientState::connected);
      }
    }
    if (a.announce_ws) {
      send(proto::to_ws(proto::SwitchReason::fallback));
    }
    if (a.wake_at) {
      const auto now = loop_->now();
      wake_.start(*a.wake_at > now ? *a.wake_at - now : std::chrono::milliseconds{0},
                  [this] { transport_event(core::transport::TransportEvent::tick); });
    } else {
      wake_.stop();
    }
    streams_.prefer_quic(transport_ == core::transport::Use::quic);
    if (!settings_.reality) {
      streams_.use_quic(quic_.pipe() != nullptr ? quic_.conn() : nullptr,
                        settings_.stream_data && quic_.streams_offered(), mtu_);
    }
  }

  // The names outside the chosen services are looked up at the resolver of the network the device is on, so
  // a new network means a new resolver. Asked again after signing in: it may be known only then.
  void follow_network_dns() {
    if (!network_applied_) {
      return;
    }
    if (auto st = platform_.network->network_changed(); !st) {
      log(Level::warn, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(st.error())}});
    }
    if (!relay_.intercepting()) {
      return;
    }
    const auto now = platform_.network->system_dns();
    if (now.empty()) {
      log(Level::warn, Event::client_dns_unknown, {});
    } else if (relay_.set_system_dns(now.front())) {
      log(Level::info, Event::client_dns_changed, {{Field::addr, std::int64_t{now.front().value}}});
    }
  }

  void on_network_change() {
    if (stopping_) {
      return;
    }
    log(Level::info, Event::client_network_changed, {});
    if (platform_.protect) {
      if (auto st = platform_.protect->reprotect(server_ip_); !st) {
        log(Level::warn, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(st.error())}});
      }
    }
    follow_network_dns();
    const bool was_quic = machine_.state() == core::transport::TransportState::quic_active;
    quic_.close();
    machine_ = core::transport::TransportMachine(core::transport::Role::client, machine_config(), loop_->now());
    apply(core::transport::Actions{.switched = was_quic, .use = core::transport::Use::ws});
    retry_.stop();
    attempt_ = 0;
    if (ws_) {
      ws_->close(1001);
    } else {
      connect();
    }
  }

  void on_text(std::string_view text) {
    auto m = proto::decode(text);
    if (!m) {
      return;
    }
    auto& msg = *m;
    if (auto* e = std::get_if<proto::ErrorMessage>(&msg)) {
      if (phase_ != Phase::tunnel && e->code == static_cast<std::uint32_t>(proto::ErrorCode::session_invalid)) {
        rejected_ = true;
      }
      return;
    }
    if (auto* c = std::get_if<proto::Challenge>(&msg); c != nullptr && phase_ == Phase::await_challenge) {
      auto nonce = core::base64::decode(c->nonce);
      if (!nonce || nonce->size() != core::auth::nonce_size) {
        ws_->close(1002);
        return;
      }
      auto proof = core::auth::login_proof(settings_.secret, *nonce, settings_.token);
      phase_ = Phase::await_session;
      send(proto::Auth{core::base64::encode(proof, true)});
      return;
    }
    if (auto* o = std::get_if<proto::UdpOffer>(&msg); o != nullptr && phase_ == Phase::tunnel) {
      auto a = machine_.on(core::transport::TransportEvent::offer, loop_->now());
      if (a.start_probe && !quic_.start(*o, quic_login())) {
        a = machine_.on(core::transport::TransportEvent::quic_failed, loop_->now());
      }
      apply(a);
      return;
    }
    if (auto* w = std::get_if<proto::Ways>(&msg); w != nullptr && phase_ == Phase::tunnel) {
      if (cb_.on_ways) {
        cb_.on_ways(*w);
      }
      return;
    }
    if (auto* rc = std::get_if<proto::RouteCatalog>(&msg); rc != nullptr && phase_ == Phase::tunnel) {
      if (catalog_ && catalog_->version == rc->version && catalog_sha_ == rc->sha256) {
        if (settings_.catalog_only) {
          finish(Errc::ok);
        }
        return;
      }
      pending_sha_ = rc->sha256;
      send(proto::CatalogRequest{rc->version});
      return;
    }
    if (auto* cat = std::get_if<proto::CatalogReply>(&msg); cat != nullptr && phase_ == Phase::tunnel) {
      catalog_ = *cat;
      catalog_sha_ = pending_sha_;
      relay_.set_names(chosen_names(catalog_, settings_.services));
      log(Level::info, Event::client_catalog,
          {{Field::count, static_cast<std::int64_t>(catalog_->services.size())}});
      if (cb_.on_catalog) {
        cb_.on_catalog(*catalog_);
      }
      if (settings_.catalog_only) {
        finish(Errc::ok);
      }
      return;
    }
    if (auto* sw = std::get_if<proto::SwitchTransport>(&msg); sw != nullptr && phase_ == Phase::tunnel) {
      transport_event(sw->to == proto::switch_to_ws ? core::transport::TransportEvent::peer_to_ws
                                                    : core::transport::TransportEvent::peer_to_quic);
      return;
    }
    if (auto* s = std::get_if<proto::SessionInfo>(&msg); s != nullptr && phase_ == Phase::await_session) {
      phase_ = Phase::tunnel;
      auto sid = core::base64::decode(s->session_id);
      std::vector<std::uint8_t> fresh;
      if (sid && sid->size() == core::auth::session_id_size) {
        fresh = std::move(*sid);
      }
      const bool resumed = !fresh.empty() && fresh == session_id_;
      session_id_ = std::move(fresh);
      mtu_ = std::clamp<unsigned>(s->mtu, 576, 9000);
      dns_.clear();
      for (const auto& d : s->dns) {
        if (auto ip = core::Ipv4::parse(d)) {
          dns_.push_back(*ip);
        }
      }
      pipe_ = std::make_unique<core::WsPipe>(
          *loop_, [this](std::span<const std::uint8_t> b) { return ws_ && ws_->send_binary(b); },
          settings_.padding_type);
      streams_.start_ws(ws_.get(), settings_.stream_data && s->streams, mtu_);
      if (!resumed) {
        quic_.close();
        machine_ = core::transport::TransportMachine(core::transport::Role::client, machine_config(), loop_->now());
      }
      apply(core::transport::Actions{.use = machine_.use(), .wake_at = machine_.wake_at()});
      arm_keepalive();
      follow_network_dns();
      if (settings_.routing == Routing::listed && !settings_.catalog_only) {
        send(proto::RouteSelect{settings_.services});
      }
      if (settings_.catalog_only) {
        retry_.start(std::chrono::seconds{5}, [this] { finish(Errc::ok); });
      }
      if (resumed && machine_.state() != core::transport::TransportState::quic_active) {
        send(proto::to_ws(proto::SwitchReason::resumed));
      }
      if (resumed) {
        attempt_ = 0;
        log(Level::info, Event::client_connected, {{Field::addr, std::int64_t{address_ ? address_->value : 0}}});
        if (tun_up_) {
          status(ClientState::connected);
        }
      }
      return;
    }
    if (std::get_if<proto::Pong>(&msg) != nullptr) {
      missed_pongs_ = 0;
    }
  }

  QuicLogin quic_login() const {
    return QuicLogin{server_ip_, settings_.sni.empty() ? settings_.server : settings_.sni, settings_.ca_file,
                     session_id_, settings_.secret};
  }

  void on_quic_closed() {
    const bool active = machine_.state() == core::transport::TransportState::quic_active;
    tunnel_.set_pipe(pipe_.get());
    quic_.drop();
    if (stopping_) {
      return;
    }
    transport_event(active ? core::transport::TransportEvent::quic_lost : core::transport::TransportEvent::quic_failed);
  }

  void on_binary(std::span<const std::uint8_t> b) {
    if (phase_ != Phase::tunnel) {
      return;
    }
    (void)tunnel_.on_message(b);
  }

  void on_address(const std::vector<core::capsule::AssignedAddress>& a) {
    for (const auto& x : a) {
      if (x.addr.version == 4) {
        address_ = x.addr.as_v4();
        break;
      }
    }
    if (tun_up_ && address_ && applied_address_ && *address_ != *applied_address_) {
      bring_down();
    }
    maybe_bring_up();
  }

  void on_routes(std::vector<core::capsule::IpRange> r) {
    const bool changed = !routes_ || *routes_ != r;
    routes_ = std::move(r);
    if (tun_up_ && changed && settings_.route_override.empty()) {
      if (auto st = platform_.network->update_routes(tun_name(), *routes_); !st) {
        log(Level::warn, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(st.error())}});
      }
      return;
    }
    maybe_bring_up();
  }

  void maybe_bring_up() {
    if (!address_ || !routes_ || tun_up_ || settings_.catalog_only) {
      return;
    }
    if (platform_.packets) {
      auto fd = platform_.packets->open(mtu_);
      if (!fd) {
        log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(fd.error())}});
        finish(fd.error());
        return;
      }
      tun_fd_ = *fd;
    } else {
      flow_ = FlowBridge::create(*loop_, platform_.flow, [this](std::span<const std::uint8_t> pkt) { from_tun(pkt); });
      if (auto st = flow_->start(mtu_); !st) {
        flow_.reset();
        log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(st.error())}});
        finish(st.error());
        return;
      }
    }
    tun_up_ = true;
    TunnelConfig cfg;
    cfg.address = *address_;
    cfg.mtu = mtu_;
    if (settings_.use_server_dns && !dns_.empty()) {
      relay_.start(*address_, dns_.front());
    }
    if (settings_.use_server_dns && settings_.routing == Routing::full) {
      cfg.dns = dns_;
      if (!dns_.empty() && platform_.network->dns_on_loopback()) {
        if (relay_.listen()) {
          cfg.dns = {core::Ipv4{0x7f000001u}};
        } else {
          log(Level::warn, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(Errc::socket)}});
        }
      }
    }
    if (settings_.use_server_dns && settings_.routing == Routing::listed && !dns_.empty()) {
      const auto original = platform_.network->system_dns();
      relay_.intercept(original.empty() ? std::nullopt : std::optional<core::Ipv4>(original.front()));
      relay_.set_names(chosen_names(catalog_, settings_.services));
      cfg.dns = {dns_.front()};
      if (platform_.network->dns_on_loopback()) {
        if (relay_.listen()) {
          cfg.dns = {core::Ipv4{0x7f000001u}};
        } else {
          log(Level::warn, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(Errc::socket)}});
        }
      }
    }
    cfg.routes = settings_.route_override.empty() ? *routes_ : settings_.route_override;
    if (auto st = platform_.network->apply(tun_name(), cfg); !st) {
      log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(st.error())}});
      finish(st.error());
      return;
    }
    network_applied_ = true;
    applied_address_ = address_;
    if (tun_fd_ >= 0) {
      auto poll = core::Poll::readable(*loop_, tun_fd_, [this](int st) {
        if (st >= 0) {
          read_tun();
        }
      });
      if (!poll) {
        log(Level::error, Event::client_platform_error, {{Field::code, static_cast<std::int64_t>(poll.error())}});
        finish(poll.error());
        return;
      }
      tun_poll_ = std::move(*poll);
    }
    attempt_ = 0;
    log(Level::info, Event::client_connected, {{Field::addr, std::int64_t{address_->value}}});
    status(ClientState::connected);
  }

  std::string tun_name() const { return platform_.flow ? platform_.flow->name() : platform_.packets->name(); }

  void read_tun() {
    for (int i = 0; i < 64 && tun_fd_ >= 0; ++i) {
      auto n = platform_.packets->read(tun_fd_, buf_);
      if (n <= 0) {
        return;
      }
      from_tun(std::span<const std::uint8_t>(buf_.data(), static_cast<std::size_t>(n)));
    }
  }

  void from_tun(std::span<const std::uint8_t> pkt) {
    if (relay_.from_tun(pkt)) {
      return;
    }
    if (streams_.input(pkt)) {
      return;
    }
    tunnel_.send_packet(pkt);
  }

  void to_tun(std::span<const std::uint8_t> pkt) {
    if (!relay_.from_tunnel(pkt)) {
      write_tun(pkt);
    }
  }

  void write_tun(std::span<const std::uint8_t> pkt) {
    if (tun_fd_ >= 0) {
      (void)platform_.packets->write(tun_fd_, pkt);
    } else if (flow_) {
      flow_->send(pkt);
    }
  }

  void arm_keepalive() {
    const auto span = settings_.keepalive_max_s > settings_.keepalive_min_s
                          ? settings_.keepalive_max_s - settings_.keepalive_min_s
                          : 0u;
    const auto secs = settings_.keepalive_min_s + (span ? core::crypto::random_u64() % (span + 1) : 0);
    keepalive_.start(std::chrono::seconds{secs}, [this] {
      if (phase_ != Phase::tunnel) {
        return;
      }
      if (++missed_pongs_ > 2) {
        ws_->close(1001);
        return;
      }
      const auto pad = static_cast<std::size_t>(core::crypto::random_u64() % 64);
      std::string padding(pad, 'x');
      send(proto::Ping{++ping_id_, padding});
      arm_keepalive();
    });
  }

  void arm_stats() {
    if (settings_.stats_interval_s == 0) {
      return;
    }
    stats_timer_.start(std::chrono::seconds{settings_.stats_interval_s}, [this] {
      if (stopping_) {
        return;
      }
      const auto& t = tunnel_.stats();
      const auto shaped = tunnel_.shaping_counters();
      log(Level::info, Event::client_stats,
          {{Field::bytes_in, static_cast<std::int64_t>(t.bytes_in)},
           {Field::bytes_out, static_cast<std::int64_t>(t.bytes_out)},
           {Field::padding, static_cast<std::int64_t>(shaped.padding)},
           {Field::dropped, static_cast<std::int64_t>(t.dropped_in + t.dropped_out)},
           {Field::reconnects, static_cast<std::int64_t>(reconnects_)},
           {Field::transport, static_cast<std::int64_t>(transport_)}});
      arm_stats();
    });
  }

  void on_ws_closed(WsClose why, int detail) {
    closed_ = why;
    closed_detail_ = detail;
    keepalive_.stop();
    streams_.stop_ws();
    if (tunnel_.pipe() == pipe_.get()) {
      tunnel_.set_pipe(nullptr);
    }
    pipe_.reset();
    if (machine_.state() != core::transport::TransportState::quic_active) {
      quic_.close();
      wake_.stop();
    }
    log(Level::info, Event::client_disconnected,
        {{Field::reason, static_cast<std::int64_t>(why)}, {Field::code, std::int64_t{detail}}});
    if (stopping_) {
      return;
    }
    if (rejected_) {
      log(Level::error, Event::client_auth_rejected, {});
      finish(Errc::auth_failed);
      return;
    }
    schedule_reconnect();
  }

  void schedule_reconnect() {
    ++attempt_;
    ++reconnects_;
    if (settings_.max_reconnects != 0 && attempt_ > settings_.max_reconnects) {
      log(Level::error, Event::client_gave_up, {{Field::attempt, std::int64_t{attempt_}}});
      finish(Errc::gave_up);
      return;
    }
    const auto delay = std::min<std::int64_t>(30000, 500LL << std::min<unsigned>(attempt_, 6u));
    log(Level::info, Event::client_reconnecting,
        {{Field::attempt, std::int64_t{attempt_}}, {Field::delay_ms, delay}});
    status(ClientState::reconnecting);
    retry_.start(std::chrono::milliseconds{delay}, [this] {
      ws_.reset();
      connect();
    });
  }

  void bring_down() {
    applied_address_.reset();
    tun_poll_.reset();
    if (flow_) {
      flow_->close();
      flow_.reset();
    }
    if (network_applied_) {
      platform_.network->revert();
      network_applied_ = false;
    }
    if (tun_fd_ >= 0) {
      platform_.packets->close();
      tun_fd_ = -1;
    }
    tun_up_ = false;
    relay_.stop();
  }

  void teardown(bool graceful) {
    keepalive_.stop();
    stats_timer_.stop();
    limit_.stop();
    retry_.stop();
    wake_.stop();
    tunnel_.set_pipe(nullptr);
    if (graceful) {
      quic_.close();
    } else {
      quic_.drop();
    }
    pipe_.reset();
    streams_.stop_ws();
    if (ws_ && graceful) {
      ws_->close(1000);
    } else {
      ws_.reset();
    }
    streams_.reset();
    bring_down();
  }

  void finish(Errc result) {
    result_ = result;
    stopping_ = true;
    teardown(true);
    status(ClientState::stopped, result);
    loop_->stop();
  }

  void shutdown() {
    if (done_) {
      return;
    }
    done_ = true;
    teardown(false);
    if (platform_.watch) {
      platform_.watch->stop();
    }
    if (platform_.protect) {
      platform_.protect->release();
    }
    loop_->run_once();
  }

  ClientSettings settings_;
  Platform platform_;
  ClientCallbacks cb_;
  std::unique_ptr<core::Loop> loop_;
  core::Tunnel tunnel_;
  core::Timer keepalive_;
  core::Timer retry_;
  core::Timer wake_;
  core::Timer stats_timer_;
  core::Timer limit_;
  core::transport::TransportMachine machine_;
  std::unique_ptr<WsClient> ws_;
  std::unique_ptr<core::WsPipe> pipe_;
  // Declared after ws_: the carrier refers to it. Before quic_, which calls it when it goes.
  StreamRouting streams_;
  QuicPath quic_;
  std::vector<std::uint8_t> session_id_;
  std::optional<proto::CatalogReply> catalog_;
  std::string catalog_sha_;
  std::string pending_sha_;
  core::transport::Use transport_ = core::transport::Use::ws;
  core::Ipv4 server_ip_{};
  Phase phase_ = Phase::idle;
  std::optional<core::Ipv4> address_;
  std::optional<core::Ipv4> applied_address_;
  std::optional<std::vector<core::capsule::IpRange>> routes_;
  std::vector<core::Ipv4> dns_;
  DnsRelay relay_;
  unsigned mtu_ = 1280;
  int tun_fd_ = -1;
  bool tun_up_ = false;
  std::unique_ptr<core::Poll> tun_poll_;
  std::shared_ptr<FlowBridge> flow_;
  bool network_applied_ = false;
  bool stopping_ = false;
  bool rejected_ = false;
  bool done_ = false;
  unsigned attempt_ = 0;
  WsClose closed_ = WsClose::none;
  int closed_detail_ = 0;
  std::uint64_t reconnects_ = 0;
  unsigned missed_pongs_ = 0;
  std::uint64_t ping_id_ = 0;
  Errc result_ = Errc::ok;
  std::array<std::uint8_t, 65536> buf_{};
};

}

long PacketIO::read(int fd, std::span<std::uint8_t> out) { return ::read(fd, out.data(), out.size()); }

bool PacketIO::write(int fd, std::span<const std::uint8_t> packet) {
  return ::write(fd, packet.data(), packet.size()) == static_cast<long>(packet.size());
}

core::Result<std::unique_ptr<Client>> Client::create(ClientSettings settings, Platform platform, ClientCallbacks cb,
                                                     std::shared_ptr<core::TrafficShaping> shaping) {
  if (settings.server.empty() || !core::auth::valid_token_format(settings.token) ||
      settings.secret.size() != core::auth::secret_size || !platform.packets == !platform.flow || !platform.network ||
      settings.keepalive_min_s == 0) {
    return core::fail(Errc::invalid_argument);
  }
  auto loop = core::Loop::create();
  if (!loop) {
    return core::fail(loop.error());
  }
  return std::unique_ptr<Client>(
      new ClientImpl(std::move(settings), std::move(platform), std::move(cb), std::move(shaping), std::move(*loop)));
}

}
