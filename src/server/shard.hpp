#pragma once

#include <array>
#include <atomic>
#include <map>
#include <unordered_map>
#include <memory>
#include <vector>

#include <uv.h>

#include "core/wire/auth.hpp"
#include "core/io/loop.hpp"
#include "core/io/poll.hpp"
#include "core/wire/proto.hpp"
#include "core/quic/quic.hpp"
#include "core/base/ranges.hpp"
#include "core/transport/transport.hpp"
#include "core/dns/dns.hpp"
#include "core/wire/packet.hpp"
#include "core/io/udp.hpp"
#include "server/policy/catalog_index.hpp"
#include "server/policy/destination.hpp"
#include "server/dns/dns_proxy.hpp"
#include "core/tunnel/tunnel.hpp"
#include "server/server.hpp"

namespace roommate::server {

class IpSlice {
public:
  explicit IpSlice(core::Ipv4Prefix pool);
  std::optional<core::Ipv4> take();
  void give(core::Ipv4 ip);
  core::Ipv4 gateway() const noexcept { return core::Ipv4{pool_.network().value + 1}; }

private:
  core::Ipv4Prefix pool_;
  std::vector<bool> used_;
  std::size_t next_ = 0;
};

class WebSocketFront;
class QuicFront;
class RealityFront;
class Logins;

struct Session {
  core::auth::SessionId id{};
  std::string user_id;
  std::vector<std::uint8_t> secret;
  core::Ipv4 ip;
  std::unique_ptr<core::Tunnel> tunnel;
  std::unique_ptr<core::Pipe> ws_pipe;
  std::unique_ptr<core::Pipe> quic_pipe;
  core::quic::Conn* quic = nullptr;
  std::function<void(const core::proto::Message&)> control;
  std::unique_ptr<core::transport::TransportMachine> machine;
  std::unique_ptr<core::Timer> wake;
  std::unique_ptr<core::Timer> expiry;
  bool detached = false;
  Selection selection;
  // TCP stream payload: from the client to sockets, and from sockets to the client.
  std::uint64_t stream_up = 0;
  std::uint64_t stream_down = 0;
};

struct ListenerCounters {
  std::atomic<std::uint64_t> quic_opened{0};
  std::atomic<std::uint64_t> quic_ignored{0};
  std::atomic<std::uint64_t> reality_accepted{0};
  std::atomic<std::uint64_t> reality_relayed{0};
};

class Shard {
public:
  Shard(ServerSettings settings, ServerHooks hooks, std::unique_ptr<core::Loop> loop);
  ~Shard();

  core::Status run();
  void stop();
  ServerStats stats() const;

  core::Loop& loop() noexcept { return *loop_; }
  const ServerSettings& settings() const noexcept { return settings_; }
  ServerHooks& hooks() noexcept { return hooks_; }
  Logins& logins() noexcept { return *logins_; }
  ListenerCounters& counters() noexcept { return counters_; }

  Session* open_session(const UserRecord& user);
  Session* resume_session(const UserRecord& user, const core::auth::SessionId& id);
  void close_session(Session* s);
  void attach_ws(Session& s, std::unique_ptr<core::Pipe> pipe, std::function<void(const core::proto::Message&)> control,
                 bool resumed, bool can_use_quic);
  void detach_ws(Session& s);
  void transport_event(Session& s, core::transport::TransportEvent e);
  std::vector<core::capsule::IpRange> routes_for(const Session& s) const;
  std::vector<core::Ipv4> dns_for() const;
  std::optional<core::proto::RouteCatalog> catalog_announcement() const;
  std::optional<core::proto::CatalogReply> catalog_for(const std::string& version) const;
  void select(Session& s, const std::vector<std::string>& services);
  void policy_changed();
  void reload_certificates();
  void users_changed(std::function<void(std::size_t)> done);
  void traffic(std::function<void(std::vector<UserTraffic>)> done);
  void from_client(Session& s, std::span<const std::uint8_t> pkt);
  void count_login(bool ok);
  // TCP streams: checks and maps the destination the client asked for (a fake IP becomes the real
  // address in listed mode), with the same rules as the packet path plus the destination filter.
  StreamRefusal stream_target(Session& s, core::Endpoint& dst);
  void stream_opened() { streams_.fetch_add(1, std::memory_order_relaxed); streams_open_.fetch_add(1); }
  void stream_closed() { streams_open_.fetch_sub(1); }
  void stream_refused(StreamRefusal why);
  Session* find_session(const core::auth::SessionId& id);
  std::optional<core::proto::UdpOffer> udp_offer(const Session& s);

  void log(log::Level level, log::Event e, std::initializer_list<log::LogField> fields);

private:
  void on_tun_readable(int status);
  void apply(Session& s, const core::transport::Actions& a);
  void prepare_policy();
  core::Status start_listeners();
  void stop_listeners();
  void shut_down();
  core::transport::TransportConfig transport_config() const;
  void close_tun();
  bool own_address(core::Ipv4 a);

  ServerSettings settings_;
  ServerHooks hooks_;
  std::unique_ptr<core::Loop> loop_;
  std::unique_ptr<Logins> logins_;
  std::unique_ptr<WebSocketFront> websocket_;
  std::unique_ptr<QuicFront> quic_;
  std::unique_ptr<RealityFront> reality_;
  std::shared_ptr<const CatalogIndex> catalog_;
  IpSlice slice_;
  std::unique_ptr<DnsProxy> dns_;
  std::map<std::uint32_t, std::unique_ptr<Session>> by_ip_;
  // Bytes of sessions that have ended, per user, since the start.
  std::map<std::string, UserTraffic, std::less<>> ended_;
  std::unique_ptr<core::Timer> sweep_;
  std::array<std::uint8_t, 65536> wbuf_{};
  int tun_fd_ = -1;
  std::unique_ptr<core::Poll> tun_poll_;
  std::array<std::uint8_t, 65536> buf_{};
  std::atomic<std::uint64_t> tun_in_{0}, tun_in_bytes_{0}, tun_out_{0}, tun_out_bytes_{0}, dropped_{0}, sessions_{0},
      logins_ok_{0}, logins_rejected_{0}, dropped_policy_{0}, shaping_bytes_{0}, shaping_padding_{0}, streams_{0}, streams_refused_{0}, streams_open_{0};
  ListenerCounters counters_;
  std::vector<core::Ipv4> own_;
  std::chrono::milliseconds own_at_{-1};
};

}
