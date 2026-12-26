#include "callbacks.hpp"
#include "session_impl.hpp"

namespace roommate::core::h2 {

using Kind = Http2Event::Kind;

namespace {

int parse_status(std::string_view v) {
  if (v.size() != 3) {
    return 0;
  }
  int s = 0;
  for (char c : v) {
    if (c < '0' || c > '9') {
      return 0;
    }
    s = s * 10 + (c - '0');
  }
  return s;
}

// Callbacks are called through a copy: the owner may destroy the Session (and the original) inside one.
template <typename F, typename... A>
void call(const F& f, A&&... a) {
  if (f) {
    auto c = f;
    c(std::forward<A>(a)...);
  }
}

}

Status Http2Session::Impl::init() {
  nghttp2_session_callbacks* c = nullptr;
  if (nghttp2_session_callbacks_new(&c) != 0) {
    return fail(Errc::io);
  }
  set_callbacks(c);
  nghttp2_option* opt = nullptr;
  if (nghttp2_option_new(&opt) != 0) {
    nghttp2_session_callbacks_del(c);
    return fail(Errc::io);
  }
  nghttp2_option_set_no_auto_window_update(opt, 1);
  const int rv =
      is_server ? nghttp2_session_server_new2(&ng, c, this, opt) : nghttp2_session_client_new2(&ng, c, this, opt);
  nghttp2_option_del(opt);
  nghttp2_session_callbacks_del(c);
  if (rv != 0) {
    ng = nullptr;
    return fail(Errc::io);
  }
  std::array<nghttp2_settings_entry, 3> iv = {{
      {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, static_cast<std::uint32_t>(settings.receive.least)},
      {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, settings.max_streams},
      {NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL, 1},
  }};
  const std::size_t n = is_server && !cb.on_plain_request ? 3 : 2;
  if (nghttp2_submit_settings(ng, NGHTTP2_FLAG_NONE, iv.data(), n) != 0 ||
      nghttp2_session_set_local_window_size(ng, NGHTTP2_FLAG_NONE, 0, static_cast<std::int32_t>(settings.window)) !=
          0) {
    return fail(Errc::io);
  }
  return {};
}

// Runs until nothing is left to send or deliver. A re-entrant call (from inside a callback) only writes
// what is ready, so a caller that closes right after sending loses nothing; the outer loop delivers
// the events it queued.
void Http2Session::Impl::run() {
  if (in_recv || ng == nullptr) {
    return;
  }
  if (busy) {
    if (!ended) {
      (void)flush();
    }
    return;
  }
  busy = true;
  const auto alive = lifetime.watch();
  for (;;) {
    while (!events.empty()) {
      Http2Event e = std::move(events.front());
      events.pop_front();
      if (!deliver(e) || !alive) {
        if (alive) {
          busy = false;
        }
        return;
      }
    }
    if (end_ready) {
      end_once();
      if (!alive) {
        return;
      }
    }
    if (ended || !flush() || !alive) {
      if (alive) {
        busy = false;
      }
      return;
    }
    if (events.empty() && !end_ready) {
      break;
    }
  }
  busy = false;
}

bool Http2Session::Impl::flush() {
  const auto alive = lifetime.watch();
  // Batches go to the carrier while it has room. A carrier whose socket takes a whole batch at once
  // has room again right away and gets no drain event, so the room is asked for again after each.
  for (;;) {
    std::vector<std::uint8_t> out;
    const std::size_t room = cb.send_room ? std::function(cb.send_room)() : SIZE_MAX;
    if (room == 0) {
      break;
    }
    (void)release();
    // Frames are pulled one at a time until the room is used up. A frame is never split; one frame
    // past the room is allowed after tunnel data, so a padding capsule usually leaves with the stream
    // data it pads.
    bool grace = true;
    bool full = false;
    std::size_t at_release = 0;
    for (;;) {
      if (out.size() >= room) {
        if (!(last_tunnel_data && grace)) {
          full = true;
          break;
        }
        grace = false;
      }
      const std::uint8_t* p = nullptr;
      last_tunnel_data = false;
      const nghttp2_ssize n = nghttp2_session_mem_send2(ng, &p);
      if (n < 0) {
        end_ready = true;
        break;
      }
      if (n == 0) {
        // Everything ready has gone, or the rest was held back: held streams get their turn, unless
        // the last turn sent nothing.
        if ((at_release != 0 && out.size() == at_release - 1) || !release()) {
          break;
        }
        at_release = out.size() + 1;
        continue;
      }
      out.insert(out.end(), p, p + n);
    }
    for (auto& [id, st] : streams) {
      if (st.blocked && st.bytes <= queue_limit(st) / 2) {
        st.blocked = false;
        events.push_back({Kind::writable, id});
      }
    }
    if (!out.empty()) {
      call(cb.send, std::span<const std::uint8_t>(out));
      if (!alive) {
        return false;
      }
    }
    if (!full || end_ready) {
      break;
    }
  }
  return true;
}

void Http2Session::Impl::end_once() {
  end_ready = false;
  if (ended) {
    return;
  }
  ended = true;
  call(cb.on_end);
}

void Http2Session::Impl::decide(std::int32_t id) {
  Http2Stream* s = find(id);
  if (s == nullptr) {
    return;
  }
  const Http2Request& r = s->request;
  const bool ok = tunnel < 0 && r.method == "CONNECT" && r.protocol == connect_ip_protocol && cb.on_request &&
                  std::function(cb.on_request)(r);
  if (!ok) {
    s->refused = true;
    nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_REFUSED_STREAM);
    return;
  }
  tunnel = id;
  s->open = true;
  const std::array<nghttp2_nv, 2> nva = {make_nv(":status", "200"), make_nv("capsule-protocol", "?1")};
  const nghttp2_data_provider2 dp = body_provider();
  s->provider = true;
  if (nghttp2_submit_response2(ng, id, nva.data(), nva.size(), &dp) != 0) {
    end_ready = true;
  }
  open_window(id);
}

bool Http2Session::Impl::deliver(Http2Event& e) {
  const auto alive = lifetime.watch();
  switch (e.kind) {
    case Kind::request:
      decide(e.id);
      break;
    case Kind::plain_request:
      if (const Http2Stream* s = find(e.id)) {
        call(cb.on_plain_request, e.id, Http2Request(s->request));
      }
      break;
    case Kind::response: {
      Http2Stream* s = find(e.id);
      const bool ok = e.status >= 200 && e.status < 300;
      if (s != nullptr) {
        s->open = ok;
      }
      call(cb.on_response, e.status);
      if (!alive) {
        return false;
      }
      if (!ok) {
        end_ready = true;
      }
      break;
    }
    case Kind::body: {
      Http2Stream* s = find(e.id);
      if (s != nullptr && s->open && !ended) {
        call(cb.on_body, std::span<const std::uint8_t>(e.bytes));
      }
      break;
    }
    case Kind::connect:
      if (handlers.on_connect) {
        call(handlers.on_connect, e.id, std::string_view(e.text));
      } else {
        nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, e.id, NGHTTP2_REFUSED_STREAM);
      }
      break;
    case Kind::connect_response: {
      Http2Stream* s = find(e.id);
      const bool ok = e.status >= 200 && e.status < 300;
      if (s != nullptr) {
        s->open = ok;
      }
      call(handlers.on_response, e.id, e.status);
      if (alive && !ok && find(e.id) != nullptr) {
        nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, e.id, NGHTTP2_CANCEL);
      }
      break;
    }
    // Data and fin are delivered even when the stream has closed in the same read: the closed event
    // follows them.
    case Kind::data:
      call(handlers.on_data, e.id, std::span<const std::uint8_t>(e.bytes));
      break;
    case Kind::fin:
      call(handlers.on_fin, e.id);
      break;
    case Kind::closed:
      call(handlers.on_closed, e.id);
      break;
    case Kind::writable:
      if (find(e.id) != nullptr) {
        call(handlers.on_writable, e.id);
      }
      break;
  }
  return static_cast<bool>(alive);
}

void Http2Session::Impl::on_header(const nghttp2_headers& frame, std::string_view name, std::string_view value) {
  if (!is_server) {
    if (Http2Stream* st = find(frame.hd.stream_id); st != nullptr && name == ":status") {
      st->status = parse_status(value);
    }
    return;
  }
  if (frame.cat != NGHTTP2_HCAT_REQUEST) {
    return;
  }
  if (name == ":method") {
    request.method = value;
  } else if (name == ":protocol") {
    request.protocol = value;
  } else if (name == ":scheme") {
    request.scheme = value;
  } else if (name == ":authority") {
    request.authority = value;
  } else if (name == ":path") {
    request.path = value;
  } else if (name == "authorization") {
    request.authorization = value;
  } else if (name == "proxy-authorization") {
    request.proxy_authorization = value;
  }
}

void Http2Session::Impl::on_headers(const nghttp2_headers& frame) {
  const std::int32_t id = frame.hd.stream_id;
  if (is_server) {
    if (frame.cat == NGHTTP2_HCAT_REQUEST) {
      on_request(id);
    }
    return;
  }
  Http2Stream* st = find(id);
  if (st != nullptr && frame.cat == NGHTTP2_HCAT_RESPONSE && st->status >= 200) {
    events.push_back({st->tunnel ? Kind::response : Kind::connect_response, id, st->status});
  }
}

void Http2Session::Impl::on_request(std::int32_t id) {
  if (cb.on_plain_request) {
    add(id).request = request;
    open_window(id);
    events.push_back({Kind::plain_request, id});
    return;
  }
  const bool wants_tunnel = !request.protocol.empty();
  const bool has_tunnel = std::any_of(streams.begin(), streams.end(),
                                      [](const auto& kv) { return kv.second.tunnel && !kv.second.refused; });
  if (request.method != "CONNECT" || (wants_tunnel && has_tunnel)) {
    nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_REFUSED_STREAM);
    return;
  }
  auto& st = add(id);
  if (wants_tunnel) {
    st.tunnel = true;
    st.request = request;
    events.push_back({Kind::request, id});
    return;
  }
  open_window(id);
  events.push_back({Kind::connect, id, 0, {}, request.authority});
}

void Http2Session::Impl::on_data(std::int32_t id, std::span<const std::uint8_t> data) {
  Http2Stream* st = find(id);
  if (st == nullptr || st->refused) {
    nghttp2_session_consume(ng, id, data.size());
    return;
  }
  if (st->tunnel) {
    // The tunnel body is handled as soon as it is delivered.
    nghttp2_session_consume(ng, id, data.size());
    push_bytes(Kind::body, id, data);
    return;
  }
  st->window.received(data.size(), std::chrono::steady_clock::now());
  if (const auto back = unread.received(data.size(), settings.receive.total); back > 0) {
    nghttp2_session_consume_connection(ng, back);
  }
  push_bytes(Kind::data, id, data);
}

void Http2Session::Impl::push_bytes(Kind kind, std::int32_t id, std::span<const std::uint8_t> data) {
  if (!events.empty() && events.back().kind == kind && events.back().id == id) {
    auto& bytes = events.back().bytes;
    bytes.insert(bytes.end(), data.begin(), data.end());
  } else {
    events.push_back({kind, id, 0, std::vector<std::uint8_t>(data.begin(), data.end())});
  }
}

void Http2Session::Impl::on_fin(std::int32_t id) {
  if (Http2Stream* st = find(id); st != nullptr && !st->tunnel && st->open) {
    events.push_back({Kind::fin, id});
  }
}

void Http2Session::Impl::on_closed(std::int32_t id) {
  auto it = streams.find(id);
  if (it == streams.end()) {
    return;
  }
  const Http2Stream& st = it->second;
  // Bytes the owner never took no longer count.
  if (const auto back = unread.taken(st.window.unread(), settings.receive.total); back > 0) {
    nghttp2_session_consume_connection(ng, back);
  }
  stream_bytes -= st.bytes;
  const bool was_tunnel = id == tunnel || (st.tunnel && !is_server);
  const bool tcp = !st.tunnel;
  streams.erase(it);
  if (was_tunnel) {
    end_ready = true;
  } else if (tcp) {
    events.push_back({Kind::closed, id});
  }
}

// A client's stream exists for nghttp2 only once its request has gone out; a window set earlier is lost.
void Http2Session::Impl::on_headers_sent(std::int32_t id) {
  if (!is_server) {
    open_window(id);
  }
}

Http2Session::Http2Session(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Http2Session::~Http2Session() = default;

Result<std::unique_ptr<Http2Session>> Http2Session::client(Http2Callbacks cb, Http2Request req, Http2Settings s) {
  auto impl = std::make_unique<Impl>();
  impl->cb = std::move(cb);
  impl->settings = s;
  if (auto st = impl->init(); !st) {
    return fail(st.error());
  }
  const std::array<nghttp2_nv, 6> nva = {
      make_nv(":method", req.method),       make_nv(":protocol", req.protocol), make_nv(":scheme", req.scheme),
      make_nv(":authority", req.authority), make_nv(":path", req.path),         make_nv("capsule-protocol", "?1"),
  };
  const nghttp2_data_provider2 dp = body_provider();
  const std::int32_t sid = nghttp2_submit_request2(impl->ng, nullptr, nva.data(), nva.size(), &dp, nullptr);
  if (sid < 0) {
    return fail(Errc::io);
  }
  impl->tunnel = sid;
  auto& st = impl->add(sid);
  st.tunnel = true;
  st.provider = true;
  std::unique_ptr<Http2Session> out(new Http2Session(std::move(impl)));
  out->impl_->run();
  return out;
}

Result<std::unique_ptr<Http2Session>> Http2Session::server(Http2Callbacks cb, Http2Settings s) {
  auto impl = std::make_unique<Impl>();
  impl->cb = std::move(cb);
  impl->settings = s;
  impl->is_server = true;
  if (auto st = impl->init(); !st) {
    return fail(st.error());
  }
  std::unique_ptr<Http2Session> out(new Http2Session(std::move(impl)));
  out->impl_->run();
  return out;
}

Status Http2Session::feed(std::span<const std::uint8_t> in) {
  auto& s = *impl_;
  if (s.ended) {
    return fail(Errc::closed);
  }
  s.in_recv = true;
  const nghttp2_ssize n = nghttp2_session_mem_recv2(s.ng, in.data(), in.size());
  s.in_recv = false;
  const auto alive = s.lifetime.watch();
  if (n < 0) {
    // Let nghttp2 send its GOAWAY, then stop.
    s.events.clear();
    s.end_ready = false;
    if (!s.busy) {
      (void)s.flush();
    }
    if (alive) {
      s.ended = true;
    }
    return fail(Errc::malformed);
  }
  s.run();
  if (!alive) {
    return {};
  }
  if (!s.ended && !s.busy && nghttp2_session_want_read(s.ng) == 0 && nghttp2_session_want_write(s.ng) == 0) {
    s.end_once();
  }
  return {};
}

void Http2Session::resume() {
  if (!impl_->ended) {
    impl_->run();
  }
}

bool Http2Session::send(std::span<const std::uint8_t> body) {
  auto& s = *impl_;
  Http2Stream* st = s.tunnel >= 0 ? s.find(s.tunnel) : nullptr;
  if (s.ended || st == nullptr || st->bytes > s.settings.max_queued) {
    return false;
  }
  if (!body.empty()) {
    s.enqueue(*st, s.tunnel, body);
    s.run();
  }
  return true;
}

std::size_t Http2Session::queued() const noexcept {
  auto it = impl_->streams.find(impl_->tunnel);
  return it == impl_->streams.end() ? 0 : it->second.bytes;
}

bool Http2Session::ended() const noexcept { return impl_->ended; }

}
