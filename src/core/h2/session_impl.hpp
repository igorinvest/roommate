#pragma once

#include "core/h2/h2.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

#include <nghttp2/nghttp2.h>

#include "core/base/lifetime.hpp"

namespace roommate::core::h2 {

// A stream may always queue this much, however full the session is.
inline constexpr std::size_t least_queued = 16u << 10;

inline nghttp2_nv make_nv(std::string_view name, std::string_view value) {
  return nghttp2_nv{reinterpret_cast<std::uint8_t*>(const_cast<char*>(name.data())),
                    reinterpret_cast<std::uint8_t*>(const_cast<char*>(value.data())), name.size(), value.size(),
                    NGHTTP2_NV_FLAG_NONE};
}

struct Http2Event {
  enum class Kind : std::uint8_t {
    request,
    plain_request,
    response,
    body,
    connect,
    connect_response,
    data,
    fin,
    closed,
    writable
  };
  Http2Event(Kind k, std::int32_t i, int st = 0, std::vector<std::uint8_t> b = {}, std::string t = {})
      : kind(k), id(i), status(st), bytes(std::move(b)), text(std::move(t)) {}
  Kind kind;
  std::int32_t id = 0;
  int status = 0;
  std::vector<std::uint8_t> bytes;
  std::string text;
};

struct Http2Stream {
  explicit Http2Stream(std::size_t least) : window(least, std::chrono::steady_clock::now()) {}
  bool tunnel = false;
  Http2Request request;
  bool open = false;
  bool refused = false;
  std::deque<std::vector<std::uint8_t>> tx;
  std::size_t front = 0;
  std::size_t bytes = 0;
  bool provider = false;
  bool deferred = false;
  // Held back by the scheduler (tunnel first, TCP streams in turn); resumed by release().
  bool held = false;
  bool yield = false;
  bool fin = false;
  bool blocked = false;
  ReceiveWindow window;
  int status = 0;
  std::size_t writes = 0;
};

struct Http2Session::Impl {
  Http2Callbacks cb;
  StreamHandlers handlers;
  Http2Settings settings;
  bool is_server = false;
  nghttp2_session* ng = nullptr;
  Lifetime lifetime;

  std::int32_t tunnel = -1;
  bool last_tunnel_data = false;
  bool ended = false;
  bool end_ready = false;
  bool in_recv = false;
  bool busy = false;

  Http2Request request;
  std::map<std::int32_t, Http2Stream> streams;
  std::size_t stream_bytes = 0;
  ConnectionWindow unread;
  std::deque<Http2Event> events;

  ~Impl() {
    lifetime.end();
    if (ng != nullptr) {
      nghttp2_session_del(ng);
    }
  }

  Status init();
  void run();
  bool flush();
  bool deliver(Http2Event& e);
  void decide(std::int32_t id);
  void end_once();
  Http2Stream* find(std::int32_t id) {
    auto it = streams.find(id);
    return it == streams.end() ? nullptr : &it->second;
  }
  Http2Stream& add(std::int32_t id) { return streams.try_emplace(id, settings.receive.least).first->second; }
  // What the TCP streams hold, without `id`.
  std::size_t held(std::int32_t id, std::chrono::steady_clock::time_point now) const {
    std::size_t sum = 0;
    for (const auto& [other, st] : streams) {
      sum += other == id || st.tunnel ? 0 : st.window.held(now);
    }
    return sum;
  }
  void open_window(std::int32_t id);
  void enqueue(Http2Stream& s, std::int32_t id, std::span<const std::uint8_t> data);
  bool release();
  bool tunnel_ready();
  bool others_waiting(std::int32_t self);
  void kick(Http2Stream& s, std::int32_t id);
  // How much a TCP stream may queue: streams whose peer takes nothing must not use up all of it.
  std::size_t queue_limit(const Http2Stream& s) const {
    return fair_share(settings.session_queued, stream_bytes - s.bytes, least_queued, settings.stream_queued);
  }

  // What nghttp2 reports and asks for (callbacks.cpp). They only record events; deliver() tells the owner.
  void on_header(const nghttp2_headers& frame, std::string_view name, std::string_view value);
  void on_headers(const nghttp2_headers& frame);
  void on_request(std::int32_t id);
  void on_data(std::int32_t id, std::span<const std::uint8_t> data);
  void on_fin(std::int32_t id);
  void on_closed(std::int32_t id);
  void on_headers_sent(std::int32_t id);
  nghttp2_ssize read(std::int32_t id, std::span<std::uint8_t> buf, std::uint32_t& flags);
  // Adds to the event before it when that one is for the same stream.
  void push_bytes(Http2Event::Kind kind, std::int32_t id, std::span<const std::uint8_t> data);
};

}
