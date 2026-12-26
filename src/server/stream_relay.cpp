#include "server/stream_relay.hpp"

#include <algorithm>
#include <memory>
#include <vector>

#include "core/io/tcp.hpp"
#include "server/policy/destination.hpp"
#include "server/server_core.hpp"
#include "server/sessions/stream_user.hpp"

namespace roommate::server {

struct StreamRelay::Tcp {
  std::unique_ptr<core::TcpStream> sock;
  bool connected = false;
  bool paused = false;
  bool counted = false;
  std::chrono::milliseconds deadline{0};
  std::chrono::milliseconds active{0};
  // Bytes and fin that arrive before the connect completes. The stream window bounds them: nothing is
  // acknowledged until it has been written.
  std::vector<std::vector<std::uint8_t>> early;
  bool early_fin = false;
};

StreamRelay::StreamRelay(ServerCore& server, std::function<StreamUser*()> user, Accepts accepts)
    : server_(server), user_(std::move(user)), accepts_(accepts), timer_(server_.loop()) {
  tokens_ = server_.settings().streams.connect_rate;
  refilled_ = server_.loop().now();
  timer_.start(std::chrono::seconds(1), std::chrono::seconds(1), [this] { on_timer(); });
}

StreamRelay::~StreamRelay() { close_all(); }

void StreamRelay::bind(core::StreamCarrier& carrier) {
  carrier_ = &carrier;
  carrier.set_handlers({.on_connect = [this](core::StreamId id, std::string_view a) { connect(id, a); },
                        .on_data = [this](core::StreamId id, std::span<const std::uint8_t> d) { on_data(id, d); },
                        .on_fin = [this](core::StreamId id) { on_fin(id); },
                        .on_closed = [this](core::StreamId id) { on_closed(id); },
                        .on_writable = [this](core::StreamId id) { on_writable(id); }});
}

void StreamRelay::close_all() {
  std::vector<core::StreamId> ids;
  for (const auto& [id, t] : tcps_) {
    ids.push_back(id);
  }
  for (auto id : ids) {
    close(id);
  }
  carrier_ = nullptr;
}

bool StreamRelay::take_token() {
  const auto rate = static_cast<double>(server_.settings().streams.connect_rate);
  const auto now = server_.loop().now();
  tokens_ = std::min(rate, tokens_ + rate * static_cast<double>((now - refilled_).count()) / 1000.0);
  refilled_ = now;
  if (tokens_ < 1.0) {
    return false;
  }
  tokens_ -= 1.0;
  return true;
}

void StreamRelay::refuse(core::StreamId id, StreamRefusal why) {
  server_.counters().streams_refused.add();
  server_.log(log::Level::debug, log::Event::stream_refused, {{log::Field::reason, why}});
  if (carrier_ != nullptr) {
    carrier_->refuse(id, http_status(why));
  }
}

void StreamRelay::connect(core::StreamId id, std::string_view authority) {
  const auto& cfg = server_.settings().streams;
  // The switch is about how the tunnel sends TCP. Without a tunnel, streams are all there is.
  if (!cfg.enabled && accepts_ == Accepts::addresses) {
    refuse(id, StreamRefusal::disabled);
    return;
  }
  StreamUser* user = user_ ? user_() : nullptr;
  if (user == nullptr) {
    refuse(id, StreamRefusal::login);
    return;
  }
  auto dst = parse_authority(authority);
  const auto named = !dst && accepts_ == Accepts::names ? parse_named_authority(authority) : std::nullopt;
  if (!dst && !named) {
    refuse(id, StreamRefusal::malformed);
    return;
  }
  if (tcps_.size() >= cfg.max_streams) {
    refuse(id, StreamRefusal::limit);
    return;
  }
  if (!take_token()) {
    refuse(id, StreamRefusal::rate);
    return;
  }
  if (dst && dst->addr.is_v6() && !server_.ipv6()) {
    refuse(id, StreamRefusal::policy);
    return;
  }
  if (dst) {
    if (auto why = server_.rules().stream(*user, *dst); why != StreamRefusal::none) {
      refuse(id, why);
      return;
    }
  }
  auto t = std::make_unique<Tcp>();
  t->deadline = server_.loop().now() + std::chrono::milliseconds(cfg.connect_timeout_ms);
  tcps_[id] = std::move(t);
  if (dst) {
    open_socket(id, *dst);
    return;
  }
  server_.resolver().lookup(
      named->name, server_.ipv6(),
      [this, alive = lifetime_.watch(), id, named = *named](std::optional<core::Ip> found) {
        if (!alive || !tcps_.contains(id)) {
          return;
        }
        StreamUser* user = user_();
        if (!found || user == nullptr) {
          give_up(id, found ? StreamRefusal::login : StreamRefusal::name);
          return;
        }
        // The address is checked, not the name: a name can lead anywhere. The socket goes to this same address.
        const core::Destination to{*found, named.port};
        if (auto why = server_.rules().named_stream(*user, named.name, to); why != StreamRefusal::none) {
          give_up(id, why);
          return;
        }
        open_socket(id, to);
      });
}

void StreamRelay::give_up(core::StreamId id, StreamRefusal why) {
  close(id);
  refuse(id, why);
}

void StreamRelay::open_socket(core::StreamId id, const core::Destination& dst) {
  auto sock = core::TcpStream::connect(server_.loop(), core::Address::from(dst),
                                       [this, id](int status) { on_connected(id, status); });
  if (!sock) {
    give_up(id, StreamRefusal::connect);
    return;
  }
  tcps_[id]->sock = std::move(*sock);
}

void StreamRelay::on_connected(core::StreamId id, int status) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  if (status != 0) {
    give_up(id, StreamRefusal::connect);
    return;
  }
  Tcp* t = it->second.get();
  t->connected = true;
  t->counted = true;
  t->active = server_.loop().now();
  server_.counters().streams.add();
  server_.counters().streams_open.add();
  t->sock->read(
      {[this, id](std::span<const std::uint8_t> d) { on_read(id, d); }, [this, id](int st) { on_end(id, st); }}, rbuf_);
  auto early = std::move(t->early);
  for (const auto& d : early) {
    to_socket(id, d);
    if (!tcps_.contains(id)) {
      return;
    }
  }
  if (t->early_fin) {
    t->sock->shutdown();
  }
  if (carrier_ != nullptr) {
    carrier_->accept(id);
  }
}

void StreamRelay::on_read(core::StreamId id, std::span<const std::uint8_t> data) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  it->second->active = server_.loop().now();
  if (carrier_ == nullptr) {
    return;
  }
  if (StreamUser* s = user_()) {
    s->stream_down += data.size();
  }
  const bool more = carrier_->write(id, data);
  if (auto again = tcps_.find(id); !more && again != tcps_.end()) {
    again->second->sock->pause();
    again->second->paused = true;
  }
}

void StreamRelay::on_end(core::StreamId id, int status) {
  if (status == UV_EOF) {
    if (carrier_ != nullptr) {
      carrier_->finish(id);
    }
    return;
  }
  close(id);
  if (carrier_ != nullptr) {
    carrier_->reset(id);
  }
}

void StreamRelay::on_data(core::StreamId id, std::span<const std::uint8_t> data) {
  auto it = tcps_.find(id);
  if (it == tcps_.end() || data.empty()) {
    return;
  }
  if (StreamUser* s = user_()) {
    s->stream_up += data.size();
  }
  if (!it->second->connected) {
    it->second->early.emplace_back(data.begin(), data.end());
    return;
  }
  to_socket(id, data);
}

void StreamRelay::to_socket(core::StreamId id, std::span<const std::uint8_t> data) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  const auto n = data.size();
  const bool queued = it->second->sock->write(data, [this, id, n](int status) {
    auto w = tcps_.find(id);
    if (w == tcps_.end()) {
      return;
    }
    if (status < 0) {
      close(id);
      if (carrier_ != nullptr) {
        carrier_->reset(id);
      }
      return;
    }
    w->second->active = server_.loop().now();
    if (carrier_ != nullptr) {
      carrier_->consumed(id, n);
    }
  });
  if (!queued) {
    close(id);
    if (carrier_ != nullptr) {
      carrier_->reset(id);
    }
  }
}

void StreamRelay::on_fin(core::StreamId id) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  if (!it->second->connected) {
    it->second->early_fin = true;
    return;
  }
  it->second->sock->shutdown();
}

void StreamRelay::on_closed(core::StreamId id) { close(id); }

void StreamRelay::on_writable(core::StreamId id) {
  if (auto it = tcps_.find(id); it != tcps_.end() && it->second->paused) {
    it->second->paused = false;
    it->second->sock->resume();
  }
}

void StreamRelay::close(core::StreamId id) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  if (it->second->counted) {
    server_.counters().streams_open.sub();
  }
  tcps_.erase(it);
}

void StreamRelay::on_timer() {
  const auto now = server_.loop().now();
  const auto idle = std::chrono::milliseconds(std::chrono::seconds(server_.settings().streams.idle_timeout_s));
  std::vector<std::pair<core::StreamId, bool>> expired;
  for (const auto& [id, t] : tcps_) {
    if (!t->connected && now > t->deadline) {
      expired.emplace_back(id, false);
    } else if (t->connected && now - t->active > idle) {
      expired.emplace_back(id, true);
    }
  }
  for (const auto& [id, was_open] : expired) {
    close(id);
    if (was_open) {
      if (carrier_ != nullptr) {
        carrier_->reset(id);
      }
    } else {
      refuse(id, StreamRefusal::timeout);
    }
  }
}

}
