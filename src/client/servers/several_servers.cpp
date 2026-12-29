#include "client/servers/several_servers.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>
#include <utility>

#include "client/client_core.hpp"
#include "client/device.hpp"
#include "client/dns/dns_relay.hpp"
#include "client/servers/name_switch.hpp"
#include "client/servers/order.hpp"
#include "client/servers/pinned.hpp"
#include "client/servers/stand_ins.hpp"
#include "client/streams/stream_stack.hpp"
#include "core/base/text.hpp"

namespace roommate::client {

namespace {

namespace packet = core::packet;
namespace proto = core::proto;
using core::Errc;
using core::Ipv4;
using core::Ipv4Prefix;
using log::Event;
using log::Field;
using log::Level;
using namespace std::chrono_literals;

// All inside 198.18.0.0/15, which is set aside for tests of equipment and belongs to nobody on the internet: a network
// the device is on has other addresses.
constexpr Ipv4Prefix own_range{Ipv4{0xc6120000u}, 15};
constexpr Ipv4Prefix stand_in_range{Ipv4{0xc6120000u}, 16};
constexpr Ipv4 device_address{0xc6130001u};
constexpr Ipv4 dns_address{0xc6130002u};
constexpr Ipv4 loopback{0x7f000001u};

constexpr std::size_t most_stand_ins = 32768;
// Apps remember addresses for longer than they are told. As long as the servers do.
constexpr auto stand_in_idle = 24h;
constexpr auto pinned_idle = 10min;
constexpr auto tidy_every = 30s;
constexpr auto resolve_again = 5s;
// A server that is not needed any more ends what it carries.
constexpr auto unneeded_for = 60s;
constexpr unsigned usual_mtu = 1280;

class Several;

// The tunnel that one server's client sees.
class LinkFlow final : public PacketFlow {
public:
  using Outbound = std::function<void(std::span<const std::uint8_t>)>;
  explicit LinkFlow(Outbound outbound) : outbound_(std::move(outbound)) {}
  core::Status start(unsigned mtu, Inbound inbound) override {
    mtu_ = mtu;
    inbound_ = std::move(inbound);
    return {};
  }
  void write(Packets packets) override {
    for (const auto& p : packets) {
      outbound_(p);
    }
  }
  void stop() override { inbound_ = nullptr; }
  std::string name() const override { return "link"; }

  bool send(std::span<const std::uint8_t> pkt) {
    if (!inbound_) {
      return false;
    }
    inbound_(Packets(&pkt, 1));
    return true;
  }
  unsigned mtu() const noexcept { return mtu_; }

private:
  Outbound outbound_;
  Inbound inbound_;
  unsigned mtu_ = usual_mtu;
};

class LinkNetwork final : public NetworkSettings {
public:
  core::Status apply(const std::string&, const TunnelConfig& config) override {
    address_ = config.address;
    dns_ = config.dns.empty() ? std::nullopt : std::optional(config.dns.front());
    return {};
  }
  core::Status update_routes(const std::string&, const std::vector<core::capsule::IpRange>&) override { return {}; }
  void revert() override {
    address_.reset();
    dns_.reset();
  }
  const std::optional<Ipv4>& address() const noexcept { return address_; }
  const std::optional<Ipv4>& dns() const noexcept { return dns_; }

private:
  std::optional<Ipv4> address_;
  std::optional<Ipv4> dns_;
};

class LinkWatch final : public NetWatch {
public:
  core::Status start(core::Loop&, std::function<void()> on_change) override {
    on_change_ = std::move(on_change);
    return {};
  }
  void stop() override { on_change_ = nullptr; }
  void changed() {
    if (const auto call = on_change_) {
      call();
    }
  }

private:
  std::function<void()> on_change_;
};

// Protects a server's connection. While the tunnel is there it may hold the route to everything, so the way to a server
// is then not the usual one but that of the network.
class LinkProtect final : public SocketProtect {
public:
  LinkProtect(std::shared_ptr<SocketProtect> real, std::function<bool()> tunnel_up)
      : real_(std::move(real)), tunnel_up_(std::move(tunnel_up)) {}
  core::Status protect_endpoint(Ipv4 server) override {
    return tunnel_up_() ? real_->reprotect(server) : real_->protect_endpoint(server);
  }
  core::Status reprotect(Ipv4 server) override { return real_->reprotect(server); }
  void protect_socket(core::Socket fd) override { real_->protect_socket(fd); }
  void release() override { real_->release(); }

private:
  std::shared_ptr<SocketProtect> real_;
  std::function<bool()> tunnel_up_;
};

// One server: what it was set up with, and its client while there is one.
struct Link {
  explicit Link(core::Loop& loop) : again(loop) {}

  ServerSetup setup;
  std::optional<Ipv4> server_ip;
  bool resolving = false;
  core::Timer again;

  std::shared_ptr<LinkFlow> flow;
  std::shared_ptr<LinkNetwork> network;
  std::shared_ptr<LinkWatch> watch;
  std::unique_ptr<ClientCore> client;
  bool ending = false;
  // It ended by itself and will not be tried again, as when the user was removed there.
  std::optional<Errc> failed;
  bool was_up = false;
};

class Several final : public SeveralServers {
public:
  Several(std::vector<ServerSetup> servers, Platform platform, SeveralCallbacks callbacks,
          std::unique_ptr<core::Loop> loop);
  ~Several() override;

  core::Status run() override;
  void stop() override {
    post([this] { finish(Errc::ok); });
  }
  void woke() override {
    post([this] {
      for (auto& l : links_) {
        if (l->client) {
          l->client->woke();
        }
      }
    });
  }
  void select(std::size_t server, std::vector<std::string> services) override;
  void arrange(std::vector<std::size_t> sequence, std::vector<bool> takes_over) override;

private:
  // Where a packet goes.
  struct Where {
    enum class Kind : std::uint8_t { server, wait, unreachable };
    Kind kind = Kind::unreachable;
    std::size_t server = 0;
    Ipv4 there;
  };

  void post(core::Loop::Task task);
  void log(std::size_t server, Level level, Event e, std::initializer_list<log::LogField> fields);

  // The servers.
  void look_after_servers();
  void begin(std::size_t i);
  void find(std::size_t i);
  void resolve(std::size_t i);
  void start(std::size_t i);
  void end(std::size_t i);
  void ended(std::size_t i, Errc why);
  void on_status(std::size_t i, const StatusInfo& s);
  void on_list(std::size_t i, const proto::CatalogReply& list);
  void on_ways(std::size_t i, const proto::Ways& ways);
  void renew_offer(std::size_t i);
  void set_reach(std::size_t i, Reach reach);
  Errc first_failure() const;

  // The device.
  void bring_up();
  std::vector<core::capsule::IpRange> routes() const;
  void routes_changed();
  void on_network_change();
  void status();
  void finish(Errc result);
  void close_when_all_ended();

  // Packets.
  void from_device(std::span<const std::uint8_t> pkt);
  void from_server(std::size_t i, std::span<const std::uint8_t> pkt);
  void to_device(std::span<const std::uint8_t> pkt);
  Where where(Ipv4 site, const packet::Ports4& ports, bool opens);
  std::optional<Ipv4> here(std::size_t i, Ipv4 there, const packet::Ports4& ports);
  std::optional<StreamStack::Way> way_for(const StreamStack::Key& key);
  bool readdress_quoted(std::span<std::uint8_t> pkt, std::size_t server, bool to_server);
  Order::Way way_for_name(std::string_view name) const;
  bool up(std::size_t i) const { return order_.at(i).reach == Reach::up; }

  std::unique_ptr<core::Loop> loop_;
  core::Lifetime lifetime_;
  Platform platform_;
  SeveralCallbacks callbacks_;
  Order order_;
  StandIns stand_ins_{stand_in_range, most_stand_ins};
  Pinned pinned_;
  Device device_;
  DnsRelay loopback_dns_;
  NameSwitch names_;
  // The servers' own names: looked up at the network's resolver, whoever lists them, or a server that is down could
  // never be found again.
  std::set<std::string> hosts_;
  std::unique_ptr<StreamStack> streams_;
  // After the stack: a client takes its streams out of it as it goes.
  std::vector<std::unique_ptr<Link>> links_;
  core::Timer tidy_;
  core::Timer unneeded_;

  std::vector<core::capsule::IpRange> applied_routes_;
  std::vector<std::uint8_t> scratch_;
  std::optional<ClientState> told_;
  bool finishing_ = false;
  bool finished_ = false;
  Errc result_ = Errc::ok;
};

core::ProtectSocket first_protect(const std::vector<ServerSetup>& servers) {
  const auto protect = servers.front().protect;
  return protect ? core::ProtectSocket([protect](core::Socket fd) { protect->protect_socket(fd); }) : nullptr;
}

Several::Several(std::vector<ServerSetup> servers, Platform platform, SeveralCallbacks callbacks,
                 std::unique_ptr<core::Loop> loop)
    : loop_(std::move(loop)),
      platform_(std::move(platform)),
      callbacks_(std::move(callbacks)),
      order_(servers.size()),
      device_(*loop_, platform_, [this](std::span<const std::uint8_t> pkt) { from_device(pkt); }),
      loopback_dns_(*loop_, DnsRelay::Hooks{.protect = nullptr,
                                            .tunnel_up = [] { return true; },
                                            .to_tunnel =
                                                [this](std::span<const std::uint8_t> pkt) {
                                                  from_device(pkt);
                                                  return true;
                                                },
                                            .to_tun = [](std::span<const std::uint8_t>) {}}),
      names_(*loop_,
             NameSwitch::Hooks{.way = [this](std::string_view name) { return way_for_name(name); },
                               .everything = [this](std::size_t i) { return order_.at(i).offer.everything; },
                               .ask =
                                   [this](std::size_t i, std::uint16_t port, std::span<const std::uint8_t> query) {
                                     const auto& l = *links_[i];
                                     if (!up(i) || !l.network || !l.network->address() || !l.network->dns()) {
                                       return false;
                                     }
                                     const auto pkt = packet::build_udp_v4(*l.network->address(), port,
                                                                           *l.network->dns(), 53, query);
                                     return !pkt.empty() && l.flow->send(pkt);
                                   },
                               .address =
                                   [this](std::size_t i, Ipv4 there) {
                                     // The address itself, when packets to it go to this server anyway.
                                     const auto way = order_.for_address(there);
                                     return way == Order::Way{Order::Way::Kind::server, i} && !own_range.contains(there)
                                                ? there
                                                : stand_ins_.give({i, there}, loop_->now());
                                   },
                               .to_device = [this](std::span<const std::uint8_t> pkt) { to_device(pkt); },
                               .protect = first_protect(servers)}),
      tidy_(*loop_),
      unneeded_(*loop_) {
  for (std::size_t i = 0; i < servers.size(); ++i) {
    auto link = std::make_unique<Link>(*loop_);
    link->setup = std::move(servers[i]);
    auto& s = link->setup.settings;
    s.routing = Routing::listed;
    s.route_override.clear();
    s.use_server_dns = true;
    s.catalog_only = false;
    s.time_limit_s = 0;
    s.max_reconnects = 0;
    hosts_.insert(core::normalize_domain(s.server));
    links_.push_back(std::move(link));
    order_.at(i).takes_over = links_[i]->setup.takes_over;
    renew_offer(i);
  }
}

Several::~Several() {
  links_.clear();
  streams_.reset();
  device_.close();
  loop_->run_once();
  lifetime_.end();
}

void Several::post(core::Loop::Task task) {
  loop_->post([alive = lifetime_.watch(), task = std::move(task)] {
    if (alive) {
      task();
    }
  });
}

void Several::log(std::size_t server, Level level, Event e, std::initializer_list<log::LogField> fields) {
  if (callbacks_.log) {
    callbacks_.log(server, level, e, std::span(fields.begin(), fields.size()));
  }
}

core::Status Several::run() {
  if (platform_.watch) {
    (void)platform_.watch->start(*loop_, [this] { on_network_change(); });
  }
  if (std::any_of(links_.begin(), links_.end(), [](const auto& l) { return l->setup.settings.stream_data; })) {
    auto stack = StreamStack::create(*loop_, [this](std::span<const std::uint8_t> pkt) { to_device(pkt); }, usual_mtu);
    if (stack) {
      streams_ = std::move(*stack);
      streams_->set_choice([this](const StreamStack::Key& key) { return way_for(key); });
    } else {
      log(0, Level::error, Event::client_platform_error, {{Field::code, stack.error()}});
    }
  }
  tidy_.start(tidy_every, tidy_every, [this] {
    stand_ins_.expire(loop_->now() - stand_in_idle);
    pinned_.expire(loop_->now() - pinned_idle);
  });
  post([this] {
    status();
    look_after_servers();
  });
  loop_->run();
  if (platform_.watch) {
    platform_.watch->stop();
  }
  return result_ == Errc::ok ? core::Status{} : core::fail(result_);
}

void Several::select(std::size_t server, std::vector<std::string> services) {
  post([this, server, services = std::move(services)] {
    if (server >= links_.size()) {
      return;
    }
    auto& l = *links_[server];
    l.setup.settings.services = services;
    if (l.client) {
      l.client->select(services);
    }
    renew_offer(server);
    routes_changed();
  });
}

void Several::arrange(std::vector<std::size_t> sequence, std::vector<bool> takes_over) {
  post([this, sequence = std::move(sequence), takes_over = std::move(takes_over)] {
    if (takes_over.size() != links_.size() || !order_.arrange(sequence)) {
      return;
    }
    for (std::size_t i = 0; i < links_.size(); ++i) {
      order_.at(i).takes_over = takes_over[i];
    }
    look_after_servers();
  });
}

// ---- The servers

// Starts the ones that are needed, and ends the others after a while.
void Several::look_after_servers() {
  if (finishing_) {
    return;
  }
  bool too_many = false;
  for (std::size_t i = 0; i < links_.size(); ++i) {
    if (order_.wanted(i)) {
      begin(i);
    } else {
      too_many = too_many || links_[i]->client;
      // Its address now: later the question might have to go through a tunnel that leads nowhere.
      find(i);
    }
  }
  if (!too_many) {
    unneeded_.stop();
  } else if (!unneeded_.active()) {
    unneeded_.start(unneeded_for, [this] {
      for (std::size_t i = 0; i < links_.size(); ++i) {
        if (!order_.wanted(i)) {
          end(i);
        }
      }
    });
  }
}

void Several::begin(std::size_t i) {
  auto& l = *links_[i];
  if (l.client || l.resolving || l.failed || l.again.active()) {
    return;
  }
  find(i);
  if (l.server_ip) {
    start(i);
  }
}

void Several::find(std::size_t i) {
  auto& l = *links_[i];
  if (l.server_ip || l.resolving || l.again.active()) {
    return;
  }
  l.server_ip = Ipv4::parse(l.setup.settings.server);
  if (!l.server_ip) {
    resolve(i);
  }
}

// Not a blocking lookup: once the tunnel is there, the system's question comes back to this very thread.
void Several::resolve(std::size_t i) {
  struct Request {
    uv_getaddrinfo_t uv{};
    std::function<void(std::optional<Ipv4>)> done;
  };
  auto& l = *links_[i];
  l.resolving = true;
  if (order_.wanted(i)) {
    on_status(i, StatusInfo{.state = ClientState::connecting});
  }
  auto* request = new Request;
  request->uv.data = request;
  request->done = [this, i, alive = lifetime_.watch()](std::optional<Ipv4> found) {
    if (!alive || finishing_) {
      return;
    }
    auto& link = *links_[i];
    link.resolving = false;
    if (found) {
      link.server_ip = found;
      look_after_servers();
      return;
    }
    if (order_.wanted(i)) {
      on_status(i, StatusInfo{.state = ClientState::reconnecting, .closed = WsClose::connect_failed, .attempt = 2});
    }
    link.again.start(resolve_again, [this] { look_after_servers(); });
  };
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  const int st = uv_getaddrinfo(
      loop_->native(), &request->uv,
      [](uv_getaddrinfo_t* uv, int status, addrinfo* found) {
        const std::unique_ptr<Request> r(static_cast<Request*>(uv->data));
        std::optional<Ipv4> address;
        if (status == 0 && found != nullptr) {
          address = Ipv4{ntohl(reinterpret_cast<const sockaddr_in*>(found->ai_addr)->sin_addr.s_addr)};
        }
        uv_freeaddrinfo(found);
        r->done(address);
      },
      l.setup.settings.server.c_str(), nullptr, &hints);
  if (st != 0) {
    const std::unique_ptr<Request> r(request);
    r->done(std::nullopt);
  }
}

void Several::start(std::size_t i) {
  auto& l = *links_[i];
  l.ending = false;
  l.was_up = false;
  l.flow = std::make_shared<LinkFlow>([this, i](std::span<const std::uint8_t> pkt) { from_server(i, pkt); });
  l.network = std::make_shared<LinkNetwork>();
  l.watch = std::make_shared<LinkWatch>();
  Platform platform;
  platform.flow = l.flow;
  platform.network = l.network;
  platform.watch = l.watch;
  if (l.setup.protect) {
    platform.protect = std::make_shared<LinkProtect>(l.setup.protect, [this] { return device_.address().has_value(); });
  }
  ClientCallbacks callbacks;
  callbacks.on_status = [this, i](const StatusInfo& s) { on_status(i, s); };
  callbacks.on_catalog = [this, i](const proto::CatalogReply& list) { on_list(i, list); };
  callbacks.on_ways = [this, i](const proto::Ways& ways) { on_ways(i, ways); };
  if (callbacks_.log) {
    callbacks.log = [this, i](Level level, Event e, std::span<const log::LogField> fields) {
      callbacks_.log(i, level, e, fields);
    };
  }
  auto settings = l.setup.settings;
  settings.stream_data = settings.stream_data && streams_ != nullptr;
  l.client =
      std::make_unique<ClientCore>(std::move(settings), std::move(platform), std::move(callbacks), l.setup.shaping,
                                   SharedParts{*loop_, streams_.get(), *l.server_ip,
                                               [this, i](Errc why) { post([this, i, why] { ended(i, why); }); }});
  if (const auto st = l.client->start(); !st) {
    l.client.reset();
    on_status(i, StatusInfo{.state = ClientState::reconnecting, .error = st.error(), .attempt = 2});
    l.again.start(resolve_again, [this] { look_after_servers(); });
  }
}

void Several::end(std::size_t i) {
  auto& l = *links_[i];
  l.again.stop();
  if (l.client && !l.ending) {
    l.ending = true;
    l.client->stop();
  }
}

void Several::ended(std::size_t i, Errc why) {
  auto& l = *links_[i];
  const bool meant = l.ending;
  l.ending = false;
  l.client.reset();
  l.flow.reset();
  l.network.reset();
  l.watch.reset();
  pinned_.forget(i);
  if (finishing_) {
    close_when_all_ended();
    return;
  }
  if (!meant) {
    l.failed = why;
  }
  order_.at(i).reach = meant ? Reach::waiting : Reach::down;
  if (callbacks_.on_server) {
    callbacks_.on_server(i, StatusInfo{.state = ClientState::stopped, .error = meant ? Errc::ok : why});
  }
  if (const auto all = first_failure(); all != Errc::ok) {
    finish(all);
    return;
  }
  status();
  look_after_servers();
}

// Why there is nothing left to do; ok while there is.
Errc Several::first_failure() const {
  for (const auto& l : links_) {
    if (!l->failed) {
      return Errc::ok;
    }
  }
  return *links_.front()->failed;
}

void Several::on_status(std::size_t i, const StatusInfo& s) {
  auto& l = *links_[i];
  if (s.state == ClientState::stopped || l.ending) {
    return;  // ended() tells
  }
  if (s.state == ClientState::connected) {
    l.was_up = true;
    set_reach(i, Reach::up);
  } else {
    // Right after a connection is lost it may come back at once, so nothing moves before an attempt has failed.
    const bool failed = s.state == ClientState::reconnecting && s.attempt >= (l.was_up ? 2u : 1u);
    set_reach(i, failed ? Reach::down : Reach::waiting);
    if (failed) {
      l.was_up = false;
    }
  }
  if (callbacks_.on_server) {
    callbacks_.on_server(i, s);
  }
  status();
}

void Several::set_reach(std::size_t i, Reach reach) {
  if (order_.at(i).reach == reach) {
    return;
  }
  order_.at(i).reach = reach;
  if (reach == Reach::down) {
    pinned_.forget(i);
  }
  if (reach == Reach::up) {
    bring_up();
  }
  // Not from inside the client that has told this.
  post([this] { look_after_servers(); });
}

void Several::renew_offer(std::size_t i) {
  const auto& setup = links_[i]->setup;
  auto& offer = order_.at(i).offer;
  offer = setup.everything ? Offer{.names = {}, .ranges = {}, .everything = true}
          : setup.list     ? offer_from(*setup.list, setup.settings.services)
                           : Offer{};
  offer.ranges.subtract(own_range);
}

void Several::on_list(std::size_t i, const proto::CatalogReply& list) {
  links_[i]->setup.list = list;
  renew_offer(i);
  routes_changed();
  if (callbacks_.on_list) {
    callbacks_.on_list(i, list);
  }
}

void Several::on_ways(std::size_t i, const proto::Ways& ways) {
  if (links_[i]->setup.everything != ways.everything) {
    links_[i]->setup.everything = ways.everything;
    renew_offer(i);
    routes_changed();
    post([this] { look_after_servers(); });
  }
  if (callbacks_.on_ways) {
    callbacks_.on_ways(i, ways);
  }
}

// ---- The device

std::vector<core::capsule::IpRange> Several::routes() const {
  core::IpSet all;
  all.v4 = order_.covered();
  all.v4.add(own_range);
  return core::capsule::to_ip_ranges(all);
}

void Several::bring_up() {
  if (device_.opened() || finishing_) {
    return;
  }
  unsigned mtu = usual_mtu;
  for (const auto& l : links_) {
    if (l->flow) {
      mtu = std::min(mtu, l->flow->mtu());
    }
  }
  const auto network_dns = platform_.network->system_dns();
  names_.set_network_dns(network_dns.empty() ? std::nullopt : std::optional(network_dns.front()));
  TunnelConfig config;
  config.address = device_address;
  config.mtu = mtu;
  config.dns = {dns_address};
  if (platform_.network->dns_on_loopback()) {
    loopback_dns_.start(device_address, dns_address);
    if (loopback_dns_.listen()) {
      config.dns = {loopback};
    }
  }
  config.routes = routes();
  applied_routes_ = config.routes;
  auto st = device_.open(mtu);
  if (st) {
    st = device_.configure(config);
  }
  if (!st) {
    log(0, Level::error, Event::client_platform_error, {{Field::code, st.error()}});
    finish(st.error());
  }
}

void Several::routes_changed() {
  if (!device_.address()) {
    return;
  }
  auto now = routes();
  if (now == applied_routes_) {
    return;
  }
  applied_routes_ = std::move(now);
  if (const auto st = device_.update_routes(applied_routes_); !st) {
    log(0, Level::warn, Event::client_platform_error, {{Field::code, st.error()}});
  }
}

void Several::on_network_change() {
  if (finishing_) {
    return;
  }
  if (device_.address()) {
    (void)platform_.network->network_changed();
    if (const auto now = platform_.network->system_dns(); !now.empty()) {
      names_.set_network_dns(now.front());
    }
  }
  for (auto& l : links_) {
    if (l->watch) {
      l->watch->changed();
    }
    l->again.stop();
  }
  look_after_servers();
}

void Several::status() {
  if (finishing_) {
    return;
  }
  auto state = device_.address() ? ClientState::reconnecting : ClientState::connecting;
  for (std::size_t i = 0; i < links_.size(); ++i) {
    if (device_.address() && up(i)) {
      state = ClientState::connected;
    }
  }
  if (told_ == state) {
    return;
  }
  told_ = state;
  if (callbacks_.on_status) {
    callbacks_.on_status(StatusInfo{.state = state, .address = device_address});
  }
}

void Several::finish(Errc result) {
  if (finishing_) {
    return;
  }
  finishing_ = true;
  result_ = result;
  tidy_.stop();
  unneeded_.stop();
  for (std::size_t i = 0; i < links_.size(); ++i) {
    end(i);
  }
  post([this] { close_when_all_ended(); });
}

void Several::close_when_all_ended() {
  if (finished_ || std::any_of(links_.begin(), links_.end(), [](const auto& l) { return l->client != nullptr; })) {
    return;
  }
  finished_ = true;
  loopback_dns_.stop();
  device_.close();
  if (callbacks_.on_status) {
    callbacks_.on_status(StatusInfo{.state = ClientState::stopped, .error = result_});
  }
  loop_->stop();
}

// ---- Packets

Order::Way Several::way_for_name(std::string_view name) const {
  return hosts_.contains(std::string(name)) ? Order::Way{} : order_.for_name(name);
}

// `opens`: the packet starts a TCP connection, so what was there on the same ports before is over.
Several::Where Several::where(Ipv4 site, const packet::Ports4& ports, bool opens) {
  using Kind = Where::Kind;
  const auto at = [this](std::size_t i, Ipv4 there) {
    const auto reach = order_.at(i).reach;
    return Where{reach == Reach::up        ? Kind::server
                 : reach == Reach::waiting ? Kind::wait
                                           : Kind::unreachable,
                 i, there};
  };
  if (site == dns_address) {
    // Queries over TCP, for long answers: only a server that carries everything answers them.
    const auto way = ports.protocol == packet::proto_tcp && ports.dst == 53 ? order_.for_name("") : Order::Way{};
    if (way.kind != Order::Way::Kind::server || !links_[way.server]->network || !links_[way.server]->network->dns()) {
      return {};
    }
    return at(way.server, *links_[way.server]->network->dns());
  }
  if (own_range.contains(site)) {
    const auto there = stand_ins_.find(site, loop_->now());
    return there ? at(there->server, there->address) : Where{};
  }
  const Pinned::Key key{ports.protocol, ports.src, ports.dst, site};
  if (const auto server = opens ? std::nullopt : pinned_.find(key, loop_->now())) {
    return at(*server, site);
  }
  const auto way = order_.for_address(site);
  if (way.kind != Order::Way::Kind::server) {
    return {};
  }
  pinned_.pin(key, way.server, loop_->now());
  return at(way.server, site);
}

std::optional<StreamStack::Way> Several::way_for(const StreamStack::Key& key) {
  if (!key.dst.is_v4()) {
    return std::nullopt;
  }
  const auto w = where(key.dst.v4(), {packet::proto_tcp, key.sport, key.dport}, true);
  if (w.kind != Where::Kind::server || !links_[w.server]->client) {
    return std::nullopt;
  }
  return StreamStack::Way{links_[w.server]->client->stream_carrier(), core::Destination{core::Ip(w.there), key.dport}};
}

void Several::from_device(std::span<const std::uint8_t> pkt) {
  const auto ports = packet::ports_v4(pkt);
  if (!ports) {
    return;  // IPv6 has no way out
  }
  const auto site = *packet::dst_v4(pkt);
  if (site == dns_address && ports->protocol == packet::proto_udp) {
    if (const auto query = packet::udp_v4(pkt); query && query->dst_port == 53) {
      names_.query(*query);
    }
    return;
  }
  if (ports->protocol == packet::proto_tcp && streams_ && streams_->input(pkt)) {
    return;
  }
  const auto meta = packet::inspect(pkt);
  constexpr std::uint8_t syn = 0x02, ack = 0x10;
  const auto w = where(site, *ports, meta && (meta->tcp_flags & (syn | ack)) == syn);
  if (w.kind == Where::Kind::wait) {
    return;  // the app sends it again
  }
  if (w.kind == Where::Kind::unreachable) {
    if (const auto no = packet::refusal_v4(pkt); !no.empty()) {
      to_device(no);
    }
    return;
  }
  const auto& l = *links_[w.server];
  if (!l.network || !l.network->address()) {
    return;
  }
  scratch_.assign(pkt.begin(), pkt.end());
  if (!readdress_quoted(scratch_, w.server, true) || !packet::set_src_v4(scratch_, *l.network->address()) ||
      !packet::set_dst_v4(scratch_, w.there)) {
    return;
  }
  (void)l.flow->send(scratch_);
}

// The address by which the device knows one that a server's packet comes from. Nothing: the server has no business
// sending it.
std::optional<Ipv4> Several::here(std::size_t i, Ipv4 there, const packet::Ports4& ports) {
  const auto now = loop_->now();
  if (pinned_.find({ports.protocol, ports.dst, ports.src, there}, now) == i) {
    return there;
  }
  const auto& l = *links_[i];
  if (ports.protocol == packet::proto_tcp && ports.src == 53 && l.network && l.network->dns() == there) {
    return dns_address;
  }
  if (const auto stand_in = stand_ins_.find(StandIns::There{i, there}, now)) {
    return stand_in;
  }
  return order_.at(i).offer.covers(there) && !own_range.contains(there) ? std::optional(there) : std::nullopt;
}

void Several::from_server(std::size_t i, std::span<const std::uint8_t> pkt) {
  const auto& l = *links_[i];
  const auto ports = packet::ports_v4(pkt);
  if (!ports || !l.network || packet::dst_v4(pkt) != l.network->address()) {
    return;
  }
  const auto from = *packet::src_v4(pkt);
  if (ports->protocol == packet::proto_udp && ports->src == 53 && from == l.network->dns()) {
    if (const auto answer = packet::udp_v4(pkt); answer && names_.answer(i, *answer)) {
      return;
    }
  }
  scratch_.assign(pkt.begin(), pkt.end());
  auto site = here(i, from, *ports);
  if (!packet::quoted_v4(scratch_).empty()) {
    if (!readdress_quoted(scratch_, i, false)) {
      return;
    }
    // It may come from any router on the way.
    site = site ? site : own_range.contains(from) ? std::optional(dns_address) : std::optional(from);
  }
  if (site && packet::set_src_v4(scratch_, *site) && packet::set_dst_v4(scratch_, device_address)) {
    to_device(scratch_);
  }
}

// An ICMP error quotes the packet it is about, with the addresses of the side it comes from. True when there is
// nothing to do, or when it is done.
bool Several::readdress_quoted(std::span<std::uint8_t> pkt, std::size_t server, bool to_server) {
  const auto quoted = packet::quoted_v4(pkt);
  if (quoted.empty()) {
    return true;
  }
  const auto& l = *links_[server];
  const auto ports = packet::ports_v4(quoted);
  if (!ports || !l.network || !l.network->address()) {
    return false;
  }
  // The device's error is about a packet it received, the server's about one the device sent.
  std::optional<Ipv4> site;
  if (to_server) {
    const auto w = where(*packet::src_v4(quoted), {ports->protocol, ports->dst, ports->src}, false);
    site = w.kind == Where::Kind::server && w.server == server ? std::optional(w.there) : std::nullopt;
  } else if (packet::src_v4(quoted) == l.network->address()) {
    site = here(server, *packet::dst_v4(quoted), {ports->protocol, ports->dst, ports->src});
  }
  if (!site) {
    return false;
  }
  if (to_server) {
    (void)packet::set_src_v4(quoted, *site);
    (void)packet::set_dst_v4(quoted, *l.network->address());
  } else {
    (void)packet::set_src_v4(quoted, device_address);
    (void)packet::set_dst_v4(quoted, *site);
  }
  packet::renew_icmp_v4(pkt);
  return true;
}

void Several::to_device(std::span<const std::uint8_t> pkt) {
  if (!loopback_dns_.from_tunnel(pkt)) {
    device_.write(pkt);
  }
}

}

core::Result<std::unique_ptr<SeveralServers>> SeveralServers::create(std::vector<ServerSetup> servers,
                                                                     Platform platform, SeveralCallbacks callbacks) {
  if (servers.empty() || servers.size() > most_servers || !platform.packets == !platform.flow || !platform.network) {
    return core::fail(Errc::invalid_argument);
  }
  for (const auto& s : servers) {
    if (!usable(s.settings)) {
      return core::fail(Errc::invalid_argument);
    }
  }
  auto loop = core::Loop::create();
  if (!loop) {
    return core::fail(loop.error());
  }
  platform.protect = nullptr;
  return std::make_unique<Several>(std::move(servers), std::move(platform), std::move(callbacks), std::move(*loop));
}

}
