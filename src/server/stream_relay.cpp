#include "server/stream_relay.hpp"

#include <algorithm>
#include <memory>
#include <vector>

#include <netinet/in.h>

#include "server/login.hpp"
#include "core/io/tcp.hpp"
#include "server/policy/destination.hpp"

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

StreamRelay::StreamRelay(Shard& shard, std::function<Session*()> session)
    : shard_(shard), session_(std::move(session)), timer_(shard_.loop()) {
  tokens_ = shard_.settings().streams.connect_rate;
  refilled_ = shard_.loop().now();
  timer_.start(std::chrono::seconds(1), std::chrono::seconds(1), [this] { on_timer(); });
}

StreamRelay::~StreamRelay() { close_all(); }

void StreamRelay::close_all() {
  std::vector<std::int64_t> ids;
  for (const auto& [id, t] : tcps_) {
    ids.push_back(id);
  }
  for (auto id : ids) {
    close(id);
  }
  port_.reset();
}

bool StreamRelay::take_token() {
  const auto rate = static_cast<double>(shard_.settings().streams.connect_rate);
  const auto now = shard_.loop().now();
  tokens_ = std::min(rate, tokens_ + rate * static_cast<double>((now - refilled_).count()) / 1000.0);
  refilled_ = now;
  if (tokens_ < 1.0) {
    return false;
  }
  tokens_ -= 1.0;
  return true;
}

void StreamRelay::refuse(std::int64_t id, StreamRefusal why) {
  shard_.stream_refused(why);
  if (port_ != nullptr) {
    port_->refuse(id, http_status(why));
  }
}

void StreamRelay::on_connect(std::int64_t id, std::string_view authority) {
  const auto& cfg = shard_.settings().streams;
  if (!cfg.enabled) {
    refuse(id, StreamRefusal::disabled);
    return;
  }
  Session* session = session_ ? session_() : nullptr;
  if (session == nullptr) {
    refuse(id, StreamRefusal::login);
    return;
  }
  auto dst = parse_authority(authority);
  if (!dst) {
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
  if (auto why = shard_.stream_target(*session, *dst); why != StreamRefusal::none) {
    refuse(id, why);
    return;
  }
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(dst->port);
  sa.sin_addr.s_addr = htonl(dst->addr.value);
  auto sock = core::TcpStream::connect(shard_.loop(),
                                       core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)),
                                       [this, id](int status) { on_connected(id, status); });
  if (!sock) {
    refuse(id, StreamRefusal::connect);
    return;
  }
  auto t = std::make_unique<Tcp>();
  t->sock = std::move(*sock);
  t->deadline = shard_.loop().now() + std::chrono::milliseconds(cfg.connect_timeout_ms);
  tcps_[id] = std::move(t);
}

void StreamRelay::on_connected(std::int64_t id, int status) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  if (status != 0) {
    close(id);
    refuse(id, StreamRefusal::connect);
    return;
  }
  Tcp* t = it->second.get();
  t->connected = true;
  t->counted = true;
  t->active = shard_.loop().now();
  shard_.stream_opened();
  t->sock->read({[this, id](std::span<const std::uint8_t> d) { on_read(id, d); },
                 [this, id](int st) { on_end(id, st); }},
                rbuf_);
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
  if (port_ != nullptr) {
    port_->accept(id);
  }
}

void StreamRelay::on_read(std::int64_t id, std::span<const std::uint8_t> data) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  it->second->active = shard_.loop().now();
  if (port_ == nullptr) {
    return;
  }
  if (Session* s = session_()) {
    s->stream_down += data.size();
  }
  const bool more = port_->write(id, data);
  if (auto again = tcps_.find(id); !more && again != tcps_.end()) {
    again->second->sock->pause();
    again->second->paused = true;
  }
}

void StreamRelay::on_end(std::int64_t id, int status) {
  if (status == UV_EOF) {
    if (port_ != nullptr) {
      port_->finish(id);
    }
    return;
  }
  close(id);
  if (port_ != nullptr) {
    port_->reset(id);
  }
}

void StreamRelay::on_data(std::int64_t id, std::span<const std::uint8_t> data) {
  auto it = tcps_.find(id);
  if (it == tcps_.end() || data.empty()) {
    return;
  }
  if (Session* s = session_()) {
    s->stream_up += data.size();
  }
  if (!it->second->connected) {
    it->second->early.emplace_back(data.begin(), data.end());
    return;
  }
  to_socket(id, data);
}

void StreamRelay::to_socket(std::int64_t id, std::span<const std::uint8_t> data) {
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
      if (port_ != nullptr) {
        port_->reset(id);
      }
      return;
    }
    w->second->active = shard_.loop().now();
    if (port_ != nullptr) {
      port_->consumed(id, n);
    }
  });
  if (!queued) {
    close(id);
    if (port_ != nullptr) {
      port_->reset(id);
    }
  }
}

void StreamRelay::on_fin(std::int64_t id) {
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

void StreamRelay::on_closed(std::int64_t id) { close(id); }

void StreamRelay::on_writable(std::int64_t id) {
  if (auto it = tcps_.find(id); it != tcps_.end() && it->second->paused) {
    it->second->paused = false;
    it->second->sock->resume();
  }
}

void StreamRelay::close(std::int64_t id) {
  auto it = tcps_.find(id);
  if (it == tcps_.end()) {
    return;
  }
  if (it->second->counted) {
    shard_.stream_closed();
  }
  tcps_.erase(it);
}

void StreamRelay::on_timer() {
  const auto now = shard_.loop().now();
  const auto idle = std::chrono::milliseconds(std::chrono::seconds(shard_.settings().streams.idle_timeout_s));
  std::vector<std::pair<std::int64_t, bool>> expired;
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
      if (port_ != nullptr) {
        port_->reset(id);
      }
    } else {
      refuse(id, StreamRefusal::timeout);
    }
  }
}

}
