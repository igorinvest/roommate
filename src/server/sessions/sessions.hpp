#pragma once

#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/tunnel/shaping.hpp"
#include "log/log.hpp"
#include "server/platform.hpp"
#include "server/sessions/address_pool.hpp"
#include "server/sessions/session.hpp"
#include "server/stats.hpp"

namespace roommate::server {

struct Counters;
struct ServerSettings;

// The sessions of all users: opens, finds and closes them, and adds up what each user moved.
class Sessions {
public:
  struct Hooks {
    std::function<void(Session&, std::span<const std::uint8_t>)> on_packet;
    // The session is about to go.
    std::function<void(Session&)> on_close;
    std::function<void(log::Level, log::Event, std::initializer_list<log::LogField>)> log;
  };

  // `settings` and `counters` must outlive this object. `shaping` may be empty: no padding.
  Sessions(const ServerSettings& settings, Counters& counters, core::ShapingFactory shaping, Hooks hooks);

  Session* find(const core::auth::SessionId& id);
  // Null for an IPv6 address of a session that has no IPv6.
  Session* find(const core::Ip& ip);
  // Room for one more device of this user. The longest unused session, kept for a device that went away, makes way;
  // false when all of them are connected.
  bool make_room(const UserRecord& user);
  // Null when no address is left.
  Session* open(const UserRecord& user);
  // Null when there is no such session of this user.
  Session* resume(const UserRecord& user, const core::auth::SessionId& id);
  void close(Session& s);
  // For a server that stops: the sessions go without a last count or a log line.
  void clear() { by_ip_.clear(); }

  // The list as it is now: a session may be closed while going through it.
  std::vector<Session*> all();
  std::vector<UserTraffic> traffic() const;

private:
  using TrafficByUser = std::map<std::string, UserTraffic, std::less<>>;
  static void add_traffic(TrafficByUser& to, const Session& s);

  const ServerSettings& settings_;
  Counters& counters_;
  core::ShapingFactory shaping_;
  Hooks hooks_;
  AddressPool addresses_;
  std::map<std::uint32_t, std::unique_ptr<Session>> by_ip_;
  // Bytes of sessions that have ended, since the start.
  TrafficByUser ended_;
};

}
