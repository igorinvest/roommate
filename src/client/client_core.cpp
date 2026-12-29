#include "client/client_core.hpp"

#include <algorithm>
#include <chrono>
#include <utility>
#include <variant>

#include "core/base/base64.hpp"
#include "core/wire/auth.hpp"

namespace roommate::client {

namespace proto = core::proto;
using core::Errc;
using core::transport::TransportEvent;
using log::Event;
using log::Field;
using log::Level;
using namespace std::chrono_literals;

namespace {

constexpr core::Ipv4 loopback{0x7f000001u};
constexpr auto catalog_wait = 5s;
constexpr std::int64_t longest_delay_ms = 30000;
constexpr std::chrono::seconds longest_attempt{15};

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

bool is(const proto::ErrorMessage& m, proto::ErrorCode code) { return m.code == static_cast<std::uint32_t>(code); }

}

ClientCore::ClientCore(ClientSettings settings, Platform platform, ClientCallbacks callbacks,
                       std::shared_ptr<core::TrafficShaping> shaping, std::unique_ptr<core::Loop> loop)
    : ClientCore(std::move(settings), std::move(platform), std::move(callbacks), std::move(shaping), std::move(loop),
                 nullptr, std::nullopt) {}

ClientCore::ClientCore(ClientSettings settings, Platform platform, ClientCallbacks callbacks,
                       std::shared_ptr<core::TrafficShaping> shaping, SharedParts shared)
    : ClientCore(std::move(settings), std::move(platform), std::move(callbacks), std::move(shaping), nullptr,
                 &shared.loop, std::optional(shared)) {}

ClientCore::ClientCore(ClientSettings settings, Platform platform, ClientCallbacks callbacks,
                       std::shared_ptr<core::TrafficShaping> shaping, std::unique_ptr<core::Loop> own, core::Loop* loop,
                       std::optional<SharedParts> shared)
    : settings_(std::move(settings)),
      platform_(std::move(platform)),
      callbacks_(std::move(callbacks)),
      own_loop_(std::move(own)),
      loop_(own_loop_ ? own_loop_.get() : loop),
      shared_(std::move(shared)),
      tunnel_(core::TunnelCallbacks{[this](std::span<const std::uint8_t> pkt) { to_device(pkt); },
                                    [this](std::vector<core::capsule::AssignedAddress> a) { on_address(a); },
                                    [this](std::vector<core::capsule::IpRange> r) { on_routes(std::move(r)); }},
              std::move(shaping)),
      device_(*loop_, platform_, [this](std::span<const std::uint8_t> pkt) { from_device(pkt); }),
      dns_relay_(
          *loop_,
          DnsRelay::Hooks{.protect = protector(),
                          .tunnel_up = [this] { return phase_ == Phase::tunnel && tunnel_.pipe() != nullptr; },
                          .to_tunnel = [this](std::span<const std::uint8_t> pkt) { return tunnel_.send_packet(pkt); },
                          .to_tun = [this](std::span<const std::uint8_t> pkt) { device_.write(pkt); }}),
      keepalive_(
          *loop_, std::chrono::seconds{settings_.keepalive_min_s}, std::chrono::seconds{settings_.keepalive_max_s},
          Keepalive::Hooks{.send = [this](proto::Ping ping) { send(ping); }, .lost = [this] { ws_->close(1001); }}),
      retry_(*loop_),
      stats_timer_(*loop_),
      time_limit_(*loop_),
      attempt_limit_(*loop_),
      streams_(
          *loop_, [this](std::span<const std::uint8_t> pkt) { to_device(pkt); },
          [this](Errc e) { platform_failed(Level::error, e); }, shared_ ? shared_->streams : nullptr),
      transports_(
          *loop_, settings_, tunnel_, streams_, protector(),
          TransportSwitch::Hooks{
              .send = [this](const proto::Message& m) { send(m); },
              .switched = [this] { on_switched(); },
              .quic_failed = [this](Errc e) { log(Level::warn, Event::client_transport, {{Field::code, e}}); }}) {}

// Calls that came after the run are still in the queue. The loop takes them as it is destroyed, when the rest of this
// object is gone.
ClientCore::~ClientCore() {
  shut_down();
  lifetime_.end();
}

void ClientCore::post(core::Loop::Task task) {
  loop_->post([alive = lifetime_.watch(), task = std::move(task)] {
    if (alive) {
      task();
    }
  });
}

core::Status ClientCore::run() {
  if (shared_) {
    return core::fail(Errc::unsupported);
  }
  if (auto st = start(); !st) {
    return st;
  }
  loop_->run();
  shut_down();
  if (result_ != Errc::ok) {
    return core::fail(result_);
  }
  return {};
}

core::Status ClientCore::start() {
  auto ip = shared_ ? std::optional(shared_->server_ip) : resolve(settings_.server);
  if (!ip) {
    platform_failed(Level::error, Errc::socket);
    return core::fail(Errc::socket);
  }
  server_ip_ = *ip;
  if (platform_.protect) {
    if (auto st = platform_.protect->protect_endpoint(server_ip_); !st) {
      platform_failed(Level::error, st.error());
      return st;
    }
  }
  if (platform_.watch) {
    (void)platform_.watch->start(*loop_, [this] { on_network_change(); });
  }
  post([this] { connect(); });
  log_stats_later();
  if (settings_.time_limit_s != 0) {
    time_limit_.start(std::chrono::seconds{settings_.time_limit_s}, [this] { finish(Errc::gave_up); });
  }
  return {};
}

void ClientCore::stop() {
  post([this] { finish(Errc::ok); });
}

void ClientCore::woke() {
  post([this] { check_connection(); });
}

void ClientCore::select(std::vector<std::string> services) {
  post([this, services = std::move(services)] {
    settings_.services = services;
    dns_relay_.set_names(chosen_names(catalog_, settings_.services));
    if (phase_ == Phase::tunnel && settings_.routing == Routing::listed) {
      send(proto::RouteSelect{settings_.services});
    }
  });
}

// ---- Connecting, and connecting again

void ClientCore::connect() {
  if (stopping()) {
    return;
  }
  phase_ = Phase::connecting;
  keepalive_.stop();
  if (!device_.opened()) {
    address_.reset();
    address6_.reset();
    routes_.reset();
  }
  status(attempt_ == 0 ? ClientState::connecting : ClientState::reconnecting);
  log(Level::info, Event::client_connecting, {{Field::attempt, attempt_}});
  ws_ = std::make_unique<WsClient>(
      *loop_, target(),
      WsClient::Callbacks{.on_open = [this] { on_open(); },
                          .on_text = [this](std::string_view text) { on_text(text); },
                          .on_binary = [this](std::span<const std::uint8_t> bytes) { on_binary(bytes); },
                          .on_close = [this](WsClose why, int detail) { on_closed(why, detail); }},
      protector());
  ws_->set_stream_padding(
      [this](std::size_t index, std::size_t n) { return tunnel_.shaping().stream_padding(index, n); },
      settings_.padding_type);
  if (!ws_->connect(server_ip_)) {
    closed_ = WsClose::connect_failed;
    closed_detail_ = 0;
    reconnect_later();
    return;
  }
  // Where packets are lost without a word, the system would go on trying for minutes.
  attempt_limit_.start(longest_attempt, [this] {
    refusal_ = WsClose::connect_failed;
    ws_->close(1001);
  });
}

WsTarget ClientCore::target() const {
  WsTarget t;
  t.host = settings_.server;
  t.sni = sni();
  t.path = settings_.path;
  t.port = settings_.port;
  t.ca_file = settings_.ca_file;
  t.pin = settings_.pin;
  t.tls = settings_.tls;
  if (const auto& reality = settings_.reality) {
    t.reality = RealityTarget{reality->public_key, reality->short_id, reality->control_type};
  }
  return t;
}

core::ProtectSocket ClientCore::protector() const {
  if (!platform_.protect) {
    return nullptr;
  }
  return [protect = platform_.protect](core::Socket fd) { protect->protect_socket(fd); };
}

void ClientCore::on_open() {
  phase_ = Phase::await_challenge;
  std::optional<std::string> resume;
  if (!session_id_.empty()) {
    resume = core::base64::encode(session_id_, true);
  }
  send(proto::Connect{settings_.token, resume});
}

void ClientCore::on_closed(WsClose why, int detail) {
  if (const auto said = std::exchange(refusal_, WsClose::none); said != WsClose::none) {
    why = said;
    detail = 0;
  }
  closed_ = why;
  closed_detail_ = detail;
  attempt_limit_.stop();
  keepalive_.stop();
  transports_.detach();
  log(Level::info, Event::client_disconnected, {{Field::reason, why}, {Field::code, detail}});
  if (stopping()) {
    return;
  }
  if (rejected_) {
    log(Level::error, Event::client_auth_rejected, {});
    finish(Errc::auth_failed);
    return;
  }
  reconnect_later();
}

void ClientCore::reconnect_later() {
  ++attempt_;
  ++reconnects_;
  if (settings_.max_reconnects != 0 && attempt_ > settings_.max_reconnects) {
    log(Level::error, Event::client_gave_up, {{Field::attempt, attempt_}});
    finish(Errc::gave_up);
    return;
  }
  const auto delay = std::min(longest_delay_ms, std::int64_t{500} << std::min(attempt_, 6u));
  log(Level::info, Event::client_reconnecting, {{Field::attempt, attempt_}, {Field::delay_ms, delay}});
  status(ClientState::reconnecting);
  retry_.start(std::chrono::milliseconds{delay}, [this] {
    ws_.reset();
    connect();
  });
}

void ClientCore::on_network_change() {
  if (stopping()) {
    return;
  }
  log(Level::info, Event::client_network_changed, {});
  if (platform_.protect) {
    if (auto st = platform_.protect->reprotect(server_ip_); !st) {
      platform_failed(Level::warn, st.error());
    }
  }
  follow_network_dns();
  transports_.restart();
  retry_.stop();
  attempt_ = 0;
  if (ws_ && !ws_->closed()) {
    ws_->close(1001);
  } else {
    // Between two attempts: nobody else would start the next one.
    ws_.reset();
    connect();
  }
}

// The names outside the chosen services are looked up at the resolver of the network the device is on, so
// a new network means a new resolver. Asked again after signing in: it may be known only then.
void ClientCore::follow_network_dns() {
  if (!device_.address()) {
    return;
  }
  if (auto st = platform_.network->network_changed(); !st) {
    platform_failed(Level::warn, st.error());
  }
  if (!dns_relay_.intercepting()) {
    return;
  }
  const auto now = platform_.network->system_dns();
  if (now.empty()) {
    log(Level::warn, Event::client_dns_unknown, {});
  } else if (dns_relay_.set_system_dns(now.front())) {
    log(Level::info, Event::client_dns_changed, {{Field::addr, now.front().value}});
  }
}

// After sleep: the connection may be long gone without a word. Ask now and give it a few seconds, instead
// of noticing at the third unanswered keep-alive.
void ClientCore::check_connection() {
  if (stopping()) {
    return;
  }
  if (phase_ == Phase::tunnel) {
    keepalive_.check_now();
  } else {
    on_network_change();
  }
}

void ClientCore::on_switched() {
  log(Level::info, Event::client_transport, {{Field::transport, transports_.use()}});
  if (device_.opened() && !stopping()) {
    status(ClientState::connected);
  }
}

// ---- Messages from the server

void ClientCore::on_text(std::string_view text) {
  if (auto m = proto::decode(text); m && expected(*m)) {
    std::visit([this](const auto& message) { on_message(message); }, *m);
  }
}

bool ClientCore::expected(const proto::Message& m) const {
  if (std::holds_alternative<proto::ErrorMessage>(m) || std::holds_alternative<proto::Pong>(m)) {
    return true;
  }
  if (std::holds_alternative<proto::Challenge>(m)) {
    return phase_ == Phase::await_challenge;
  }
  if (std::holds_alternative<proto::SessionInfo>(m)) {
    return phase_ == Phase::await_session;
  }
  return phase_ == Phase::tunnel;
}

void ClientCore::send(const proto::Message& m) {
  if (ws_) {
    ws_->send_text(proto::encode(m));
  }
}

void ClientCore::on_message(const proto::Challenge& m) {
  auto nonce = core::base64::decode(m.nonce);
  if (!nonce || nonce->size() != core::auth::nonce_size) {
    ws_->close(1002);
    return;
  }
  const auto proof = core::auth::login_proof(settings_.secret, *nonce, settings_.token);
  phase_ = Phase::await_session;
  send(proto::Auth{core::base64::encode(proof, true)});
}

void ClientCore::on_message(const proto::SessionInfo& m) {
  phase_ = Phase::tunnel;
  attempt_limit_.stop();
  const bool resumed = remember_session(m);
  transports_.attach(*ws_, resumed, m.streams, mtu_);
  keepalive_.start();
  follow_network_dns();
  if (settings_.catalog_only) {
    // A server without a catalog sends none.
    retry_.start(catalog_wait, [this] { finish(Errc::ok); });
  } else if (settings_.routing == Routing::listed) {
    send(proto::RouteSelect{settings_.services});
  }
  if (!resumed) {
    new_session_ = true;  // connected once its address is known and the device is set up
    return;
  }
  if (!transports_.quic_active()) {
    send(proto::to_ws(proto::SwitchReason::resumed));
  }
  connected();
}

void ClientCore::connected() {
  new_session_ = false;
  attempt_ = 0;
  log(Level::info, Event::client_connected, {{Field::addr, address_ ? address_->value : 0}});
  if (device_.opened()) {
    status(ClientState::connected);
  }
}

// True when it is the session this client had before.
bool ClientCore::remember_session(const proto::SessionInfo& m) {
  std::vector<std::uint8_t> id;
  if (auto decoded = core::base64::decode(m.session_id); decoded && decoded->size() == core::auth::session_id_size) {
    id = std::move(*decoded);
  }
  const bool resumed = !id.empty() && id == session_id_;
  session_id_ = std::move(id);
  mtu_ = std::clamp<unsigned>(m.mtu, 576, 9000);
  dns_.clear();
  for (const auto& text : m.dns) {
    if (auto ip = core::Ipv4::parse(text)) {
      dns_.push_back(*ip);
    }
  }
  return resumed;
}

void ClientCore::on_message(const proto::ErrorMessage& m) {
  if (phase_ != Phase::tunnel && is(m, proto::ErrorCode::session_invalid)) {
    rejected_ = true;
  } else if (is(m, proto::ErrorCode::too_many_devices)) {
    refusal_ = WsClose::too_many_devices;
  } else if (is(m, proto::ErrorCode::pool_exhausted)) {
    refusal_ = WsClose::server_full;
  }
}

void ClientCore::on_message(const proto::Pong&) { keepalive_.on_pong(); }

void ClientCore::on_message(const proto::UdpOffer& m) {
  transports_.on_offer(m, QuicLogin{server_ip_, sni(), settings_.ca_file, session_id_, settings_.secret});
}

void ClientCore::on_message(const proto::SwitchTransport& m) {
  transports_.on_event(m.to == proto::switch_to_ws ? TransportEvent::peer_to_ws : TransportEvent::peer_to_quic);
}

void ClientCore::on_message(const proto::Ways& m) {
  if (callbacks_.on_ways) {
    callbacks_.on_ways(m);
  }
}

void ClientCore::on_message(const proto::RouteCatalog& m) {
  if (!catalog_ || catalog_->version != m.version || catalog_sha_ != m.sha256) {
    requested_catalog_sha_ = m.sha256;
    send(proto::CatalogRequest{m.version});
  } else if (settings_.catalog_only) {
    finish(Errc::ok);
  }
}

void ClientCore::on_message(const proto::CatalogReply& m) {
  catalog_ = m;
  catalog_sha_ = requested_catalog_sha_;
  dns_relay_.set_names(chosen_names(catalog_, settings_.services));
  log(Level::info, Event::client_catalog, {{Field::count, catalog_->services.size()}});
  if (callbacks_.on_catalog) {
    callbacks_.on_catalog(*catalog_);
  }
  if (settings_.catalog_only) {
    finish(Errc::ok);
  }
}

// ---- The device

void ClientCore::on_address(const std::vector<core::capsule::AssignedAddress>& addresses) {
  const auto v4 = std::find_if(addresses.begin(), addresses.end(), [](const auto& a) { return a.addr.is_v4(); });
  const auto v6 = std::find_if(addresses.begin(), addresses.end(), [](const auto& a) { return a.addr.is_v6(); });
  if (v4 != addresses.end()) {
    address_ = v4->addr.v4();
    address6_ = v6 != addresses.end() ? std::optional(v6->addr.v6()) : std::nullopt;
  }
  if (device_.address() && address_ && (*address_ != *device_.address() || address6_ != device_.address6())) {
    bring_down();
    routes_.reset();  // the new ones come next
  }
  // A new session, as after a restart of the server, with the address from before: the device stays as it is.
  if (new_session_ && device_.opened() && v4 != addresses.end()) {
    connected();
  }
  bring_up_when_ready();
}

void ClientCore::on_routes(std::vector<core::capsule::IpRange> routes) {
  const bool changed = !routes_ || *routes_ != routes;
  routes_ = std::move(routes);
  if (device_.opened() && changed && settings_.route_override.empty()) {
    if (auto st = device_.update_routes(*routes_); !st) {
      platform_failed(Level::warn, st.error());
    }
    return;
  }
  bring_up_when_ready();
}

void ClientCore::bring_up_when_ready() {
  if (!address_ || !routes_ || device_.opened() || settings_.catalog_only) {
    return;
  }
  if (auto st = bring_up(); !st) {
    platform_failed(Level::error, st.error());
    finish(st.error());
    return;
  }
  connected();
}

core::Status ClientCore::bring_up() {
  if (auto st = device_.open(mtu_); !st) {
    return st;
  }
  TunnelConfig config;
  config.address = *address_;
  config.address6 = address6_;
  config.mtu = mtu_;
  config.dns = start_dns();
  config.routes = settings_.route_override.empty() ? *routes_ : settings_.route_override;
  return device_.configure(config);
}

// Returns the DNS servers for the device to ask; none leaves its own.
std::vector<core::Ipv4> ClientCore::start_dns() {
  if (!settings_.use_server_dns || dns_.empty()) {
    return {};
  }
  if (shared_) {
    return dns_;
  }
  dns_relay_.start(*address_, dns_.front());
  auto servers = dns_;
  if (settings_.routing == Routing::listed) {
    const auto original = platform_.network->system_dns();
    dns_relay_.intercept(original.empty() ? std::nullopt : std::optional(original.front()));
    dns_relay_.set_names(chosen_names(catalog_, settings_.services));
    servers = {dns_.front()};
  }
  if (platform_.network->dns_on_loopback()) {
    if (dns_relay_.listen()) {
      servers = {loopback};
    } else {
      platform_failed(Level::warn, Errc::socket);
    }
  }
  return servers;
}

void ClientCore::bring_down() {
  device_.close();
  dns_relay_.stop();
}

// ---- Packets

void ClientCore::on_binary(std::span<const std::uint8_t> bytes) {
  if (phase_ == Phase::tunnel) {
    (void)tunnel_.on_message(bytes);
  }
}

void ClientCore::from_device(std::span<const std::uint8_t> pkt) {
  if (!dns_relay_.from_tun(pkt) && !streams_.input(pkt)) {
    tunnel_.send_packet(pkt);
  }
}

void ClientCore::to_device(std::span<const std::uint8_t> pkt) {
  if (!dns_relay_.from_tunnel(pkt)) {
    device_.write(pkt);
  }
}

// ---- The end

void ClientCore::finish(Errc result) {
  result_ = result;
  phase_ = Phase::stopping;
  end_all(true);
  if (!shared_) {
    status(ClientState::stopped, result);
    loop_->stop();
    return;
  }
  const auto ended = shared_->ended;
  status(ClientState::stopped, result);
  if (ended) {
    ended(result);
  }
}

// `graceful` tells the server.
void ClientCore::end_all(bool graceful) {
  keepalive_.stop();
  stats_timer_.stop();
  time_limit_.stop();
  attempt_limit_.stop();
  retry_.stop();
  transports_.stop(graceful);
  if (ws_ && graceful) {
    ws_->close(1000);
  } else {
    ws_.reset();
  }
  streams_.reset();
  bring_down();
}

void ClientCore::shut_down() {
  if (phase_ == Phase::stopped) {
    return;
  }
  phase_ = Phase::stopped;
  end_all(false);
  if (platform_.watch) {
    platform_.watch->stop();
  }
  if (platform_.protect) {
    platform_.protect->release();
  }
  if (!shared_) {
    loop_->run_once();
  }
}

// ---- Telling the program

void ClientCore::log(Level level, Event e, std::initializer_list<log::LogField> fields) {
  if (callbacks_.log) {
    callbacks_.log(level, e, std::span(fields.begin(), fields.size()));
  }
}

void ClientCore::platform_failed(Level level, Errc e) { log(level, Event::client_platform_error, {{Field::code, e}}); }

void ClientCore::status(ClientState state, Errc error) {
  if (!callbacks_.on_status) {
    return;
  }
  StatusInfo info;
  info.state = state;
  info.address = address_.value_or(core::Ipv4{});
  info.transport = transports_.use();
  info.error = error;
  if (state == ClientState::reconnecting) {
    info.closed = closed_;
    info.closed_detail = closed_detail_;
    info.attempt = attempt_;
  }
  callbacks_.on_status(info);
}

void ClientCore::log_stats_later() {
  if (settings_.stats_interval_s == 0) {
    return;
  }
  stats_timer_.start(std::chrono::seconds{settings_.stats_interval_s}, [this] {
    const auto& t = tunnel_.stats();
    log(Level::info, Event::client_stats,
        {{Field::bytes_in, t.bytes_in},
         {Field::bytes_out, t.bytes_out},
         {Field::padding, tunnel_.shaping_counters().padding},
         {Field::dropped, t.dropped_in + t.dropped_out},
         {Field::reconnects, reconnects_},
         {Field::transport, transports_.use()}});
    log_stats_later();
  });
}

bool usable(const ClientSettings& s) {
  return !s.server.empty() && core::auth::valid_token_format(s.token) && s.secret.size() == core::auth::secret_size &&
         s.keepalive_min_s != 0;
}

core::Result<std::unique_ptr<Client>> Client::create(ClientSettings settings, Platform platform, ClientCallbacks cb,
                                                     std::shared_ptr<core::TrafficShaping> shaping) {
  if (!usable(settings) || !platform.packets == !platform.flow || !platform.network) {
    return core::fail(Errc::invalid_argument);
  }
  auto loop = core::Loop::create();
  if (!loop) {
    return core::fail(loop.error());
  }
  return std::make_unique<ClientCore>(std::move(settings), std::move(platform), std::move(cb), std::move(shaping),
                                      std::move(*loop));
}

}
