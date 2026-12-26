#include "server/sessions/sessions.hpp"

#include <algorithm>

#include "core/base/crypto.hpp"
#include "server/counters.hpp"
#include "server/settings.hpp"

namespace roommate::server {

using log::Event;
using log::Field;
using log::Level;

Sessions::Sessions(const ServerSettings& settings, Counters& counters, core::ShapingFactory shaping, Hooks hooks)
    : settings_(settings),
      counters_(counters),
      shaping_(std::move(shaping)),
      hooks_(std::move(hooks)),
      addresses_(settings.pool) {}

Session* Sessions::find(const core::auth::SessionId& id) {
  auto it = std::find_if(by_ip_.begin(), by_ip_.end(), [&](const auto& entry) { return entry.second->id == id; });
  return it != by_ip_.end() ? it->second.get() : nullptr;
}

Session* Sessions::find(const core::Ip& ip) {
  const auto v4 = ip.is_v4() ? ip.v4() : address4(ip.v6());
  auto it = by_ip_.find(v4.value);
  if (it == by_ip_.end() || (ip.is_v6() && (!it->second->ipv6 || ip != address6(v4)))) {
    return nullptr;
  }
  return it->second.get();
}

bool Sessions::make_room(const UserRecord& user) {
  std::size_t count = 0;
  Session* oldest = nullptr;
  for (auto& [ip, s] : by_ip_) {
    if (s->user_id != user.user_id) {
      continue;
    }
    ++count;
    if (s->detached && s->quic == nullptr && (oldest == nullptr || s->detached_at < oldest->detached_at)) {
      oldest = s.get();
    }
  }
  if (count < settings_.max_devices) {
    return true;
  }
  if (oldest == nullptr) {
    hooks_.log(Level::warn, Event::device_limit, {{Field::name, user.user_id}});
    return false;
  }
  close(*oldest);
  return true;
}

Session* Sessions::open(const UserRecord& user) {
  auto ip = addresses_.take();
  if (!ip) {
    hooks_.log(Level::warn, Event::pool_exhausted, {});
    return nullptr;
  }
  auto owned = std::make_unique<Session>();
  Session* s = owned.get();
  core::crypto::random_bytes(s->id);
  s->user_id = user.user_id;
  s->secret = user.secret;
  s->ip = *ip;
  s->tunnel = std::make_unique<core::Tunnel>(
      core::TunnelCallbacks{[this, s](std::span<const std::uint8_t> p) { hooks_.on_packet(*s, p); }, nullptr, nullptr},
      shaping_ ? shaping_() : core::make_shaping_off());
  by_ip_[ip->value] = std::move(owned);
  counters_.sessions.set(by_ip_.size());
  hooks_.log(Level::info, Event::session_started, {{Field::name, s->user_id}});
  return s;
}

Session* Sessions::resume(const UserRecord& user, const core::auth::SessionId& id) {
  Session* s = find(id);
  if (s == nullptr || s->user_id != user.user_id) {
    return nullptr;
  }
  s->secret = user.secret;
  hooks_.log(Level::info, Event::session_resumed, {{Field::name, s->user_id}});
  return s;
}

void Sessions::close(Session& s) {
  add_traffic(ended_, s);
  const auto shaped = s.tunnel->shaping_counters();
  counters_.shaping_bytes.add(shaped.bytes);
  counters_.shaping_padding.add(shaped.padding);
  hooks_.log(Level::info, Event::session_ended,
             {{Field::name, s.user_id}, {Field::bytes, s.tunnel->stats().bytes_out}, {Field::padding, shaped.padding}});
  hooks_.on_close(s);
  const auto ip = s.ip;
  addresses_.give(ip);
  by_ip_.erase(ip.value);
  counters_.sessions.set(by_ip_.size());
}

std::vector<Session*> Sessions::all() {
  std::vector<Session*> out;
  out.reserve(by_ip_.size());
  for (auto& [ip, s] : by_ip_) {
    out.push_back(s.get());
  }
  return out;
}

void Sessions::add_traffic(TrafficByUser& to, const Session& s) {
  auto& t = to[s.user_id];
  t.user_id = s.user_id;
  t.up += s.tunnel->stats().bytes_in + s.stream_up;
  t.down += s.tunnel->stats().bytes_out + s.stream_down;
}

std::vector<UserTraffic> Sessions::traffic() const {
  auto by_user = ended_;
  for (const auto& [ip, s] : by_ip_) {
    add_traffic(by_user, *s);
    by_user[s->user_id].connected += s->detached ? 0 : 1;
  }
  std::vector<UserTraffic> out;
  out.reserve(by_user.size());
  for (auto& [user, t] : by_user) {
    out.push_back(std::move(t));
  }
  return out;
}

}
