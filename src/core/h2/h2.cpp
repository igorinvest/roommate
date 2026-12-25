#include "core/h2/h2.hpp"
#include "core/base/varint.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

#include <nghttp2/nghttp2.h>

namespace roommate::core::h2 {

namespace {

nghttp2_nv make_nv(std::string_view name, std::string_view value) {
  return nghttp2_nv{reinterpret_cast<std::uint8_t*>(const_cast<char*>(name.data())),
                    reinterpret_cast<std::uint8_t*>(const_cast<char*>(value.data())), name.size(), value.size(),
                    NGHTTP2_NV_FLAG_NONE};
}

std::string_view view(const std::uint8_t* p, std::size_t n) { return {reinterpret_cast<const char*>(p), n}; }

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

enum class Ev : std::uint8_t { request, response, body, connect, connect_response, data, fin, closed, writable };

struct Event {
  Event(Ev k, std::int32_t i, int st = 0, std::vector<std::uint8_t> b = {}, std::string t = {})
      : kind(k), id(i), status(st), bytes(std::move(b)), text(std::move(t)) {}
  Ev kind;
  std::int32_t id = 0;
  int status = 0;
  std::vector<std::uint8_t> bytes;
  std::string text;
};

struct Stream {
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
  std::size_t unconsumed = 0;
  int status = 0;
  std::size_t writes = 0;
};

// Callbacks are called through a copy: the owner may destroy the Session (and the original) inside one.
template <typename F, typename... A>
void call(const F& f, A&&... a) {
  if (f) {
    auto c = f;
    c(std::forward<A>(a)...);
  }
}

}

struct Http2Session::Impl {
  Http2Callbacks cb;
  Http2Settings settings;
  bool is_server = false;
  nghttp2_session* ng = nullptr;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  std::int32_t tunnel = -1;
  bool last_tunnel_data = false;
  bool ended = false;
  bool end_ready = false;
  bool in_recv = false;
  bool busy = false;

  Http2Request request;
  std::map<std::int32_t, Stream> streams;
  std::size_t stream_bytes = 0;
  std::deque<Event> events;

  ~Impl() {
    *alive = false;
    if (ng != nullptr) {
      nghttp2_session_del(ng);
    }
  }

  Status init();
  void run();
  bool flush();
  bool deliver(Event& e);
  void decide(std::int32_t id);
  void end_once();
  Stream* find(std::int32_t id) {
    auto it = streams.find(id);
    return it == streams.end() ? nullptr : &it->second;
  }
  void enqueue(Stream& s, std::int32_t id, std::span<const std::uint8_t> data);
  bool release();
  bool tunnel_ready();
  bool others_waiting(std::int32_t self);
  void kick(Stream& s, std::int32_t id);
  bool over(const Stream& s) const {
    return !s.tunnel && (s.bytes > settings.stream_queued || stream_bytes > settings.session_queued);
  }

  static int on_begin_headers(nghttp2_session*, const nghttp2_frame* f, void* ud);
  static int on_header(nghttp2_session*, const nghttp2_frame* f, const std::uint8_t* name, std::size_t namelen,
                       const std::uint8_t* value, std::size_t valuelen, std::uint8_t, void* ud);
  static int on_frame_recv(nghttp2_session*, const nghttp2_frame* f, void* ud);
  static int on_data(nghttp2_session*, std::uint8_t, std::int32_t sid, const std::uint8_t* data, std::size_t len,
                     void* ud);
  static int on_stream_close(nghttp2_session*, std::int32_t sid, std::uint32_t, void* ud);
  static nghttp2_ssize read_body(nghttp2_session*, std::int32_t sid, std::uint8_t* buf, std::size_t len,
                                 std::uint32_t* flags, nghttp2_data_source*, void* ud);
};

Status Http2Session::Impl::init() {
  nghttp2_session_callbacks* c = nullptr;
  if (nghttp2_session_callbacks_new(&c) != 0) {
    return fail(Errc::io);
  }
  nghttp2_session_callbacks_set_on_begin_headers_callback(c, on_begin_headers);
  nghttp2_session_callbacks_set_on_header_callback(c, on_header);
  nghttp2_session_callbacks_set_on_frame_recv_callback(c, on_frame_recv);
  nghttp2_session_callbacks_set_on_data_chunk_recv_callback(c, on_data);
  nghttp2_session_callbacks_set_on_stream_close_callback(c, on_stream_close);
  nghttp2_option* opt = nullptr;
  if (nghttp2_option_new(&opt) != 0) {
    nghttp2_session_callbacks_del(c);
    return fail(Errc::io);
  }
  nghttp2_option_set_no_auto_window_update(opt, 1);
  const int rv = is_server ? nghttp2_session_server_new2(&ng, c, this, opt)
                           : nghttp2_session_client_new2(&ng, c, this, opt);
  nghttp2_option_del(opt);
  nghttp2_session_callbacks_del(c);
  if (rv != 0) {
    ng = nullptr;
    return fail(Errc::io);
  }
  std::array<nghttp2_settings_entry, 3> iv = {{
      {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, settings.stream_window},
      {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, settings.max_streams},
      {NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL, 1},
  }};
  const std::size_t n = is_server ? 3 : 2;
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
  auto a = alive;
  for (;;) {
    while (!events.empty()) {
      Event e = std::move(events.front());
      events.pop_front();
      if (!deliver(e) || !*a) {
        if (*a) {
          busy = false;
        }
        return;
      }
    }
    if (end_ready) {
      end_once();
      if (!*a) {
        return;
      }
    }
    if (ended || !flush() || !*a) {
      if (*a) {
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
  auto a = alive;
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
      if (st.blocked && st.bytes <= settings.stream_queued / 2 && stream_bytes <= settings.session_queued / 2) {
        st.blocked = false;
        events.push_back({Ev::writable, id});
      }
    }
    if (!out.empty()) {
      call(cb.send, std::span<const std::uint8_t>(out));
      if (!*a) {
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
  Stream* s = find(id);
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
  nghttp2_data_provider2 dp{};
  dp.read_callback = read_body;
  s->provider = true;
  if (nghttp2_submit_response2(ng, id, nva.data(), nva.size(), &dp) != 0 ||
      nghttp2_session_set_local_window_size(ng, NGHTTP2_FLAG_NONE, id, static_cast<std::int32_t>(settings.window)) !=
          0) {
    end_ready = true;
  }
}

bool Http2Session::Impl::deliver(Event& e) {
  auto a = alive;
  switch (e.kind) {
    case Ev::request:
      decide(e.id);
      break;
    case Ev::response: {
      Stream* s = find(e.id);
      const bool ok = e.status >= 200 && e.status < 300;
      if (s != nullptr) {
        s->open = ok;
      }
      call(cb.on_response, e.status);
      if (!*a) {
        return false;
      }
      if (!ok) {
        end_ready = true;
      }
      break;
    }
    case Ev::body: {
      Stream* s = find(e.id);
      if (s != nullptr && s->open && !ended) {
        call(cb.on_body, std::span<const std::uint8_t>(e.bytes));
      }
      break;
    }
    case Ev::connect:
      if (cb.on_connect) {
        call(cb.on_connect, e.id, std::string_view(e.text));
      } else {
        nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, e.id, NGHTTP2_REFUSED_STREAM);
      }
      break;
    case Ev::connect_response: {
      Stream* s = find(e.id);
      const bool ok = e.status >= 200 && e.status < 300;
      if (s != nullptr) {
        s->open = ok;
      }
      call(cb.on_connect_response, e.id, e.status);
      if (*a && !ok && find(e.id) != nullptr) {
        nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, e.id, NGHTTP2_CANCEL);
      }
      break;
    }
    // Data and fin are delivered even when the stream has closed in the same read: the closed event
    // follows them.
    case Ev::data:
      call(cb.on_stream_data, e.id, std::span<const std::uint8_t>(e.bytes));
      break;
    case Ev::fin:
      call(cb.on_stream_fin, e.id);
      break;
    case Ev::closed:
      call(cb.on_stream_closed, e.id);
      break;
    case Ev::writable:
      if (find(e.id) != nullptr) {
        call(cb.on_stream_writable, e.id);
      }
      break;
  }
  return *a;
}

int Http2Session::Impl::on_begin_headers(nghttp2_session*, const nghttp2_frame* f, void* ud) {
  auto* s = static_cast<Impl*>(ud);
  if (f->hd.type == NGHTTP2_HEADERS) {
    s->request = {};
  }
  return 0;
}

int Http2Session::Impl::on_header(nghttp2_session*, const nghttp2_frame* f, const std::uint8_t* name,
                             std::size_t namelen, const std::uint8_t* value, std::size_t valuelen, std::uint8_t,
                             void* ud) {
  auto* s = static_cast<Impl*>(ud);
  if (f->hd.type != NGHTTP2_HEADERS) {
    return 0;
  }
  const auto n = view(name, namelen);
  const auto v = view(value, valuelen);
  if (s->is_server) {
    if (f->headers.cat != NGHTTP2_HCAT_REQUEST) {
      return 0;
    }
    if (n == ":method") {
      s->request.method = v;
    } else if (n == ":protocol") {
      s->request.protocol = v;
    } else if (n == ":scheme") {
      s->request.scheme = v;
    } else if (n == ":authority") {
      s->request.authority = v;
    } else if (n == ":path") {
      s->request.path = v;
    }
    return 0;
  }
  if (n == ":status") {
    if (Stream* st = s->find(f->hd.stream_id)) {
      st->status = parse_status(v);
    }
  }
  return 0;
}

int Http2Session::Impl::on_frame_recv(nghttp2_session* ng, const nghttp2_frame* f, void* ud) {
  auto* s = static_cast<Impl*>(ud);
  const std::int32_t id = f->hd.stream_id;
  if (f->hd.type == NGHTTP2_DATA || f->hd.type == NGHTTP2_HEADERS) {
    Stream* st = s->find(id);
    if (st != nullptr && !st->tunnel && (f->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0 && st->open) {
      s->events.push_back({Ev::fin, id});
    }
  }
  if (f->hd.type != NGHTTP2_HEADERS) {
    return 0;
  }
  if (s->is_server) {
    if (f->headers.cat != NGHTTP2_HCAT_REQUEST) {
      return 0;
    }
    if (s->request.method != "CONNECT") {
      nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_REFUSED_STREAM);
      return 0;
    }
    if (!s->request.protocol.empty()) {
      const bool pending = std::any_of(s->streams.begin(), s->streams.end(),
                                       [](const auto& kv) { return kv.second.tunnel && !kv.second.refused; });
      if (pending) {
        nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_REFUSED_STREAM);
        return 0;
      }
      auto& st = s->streams[id];
      st.tunnel = true;
      st.request = s->request;
      s->events.push_back({Ev::request, id});
      return 0;
    }
    s->streams[id];
    s->events.push_back({Ev::connect, id, 0, {}, s->request.authority});
    return 0;
  }
  Stream* st = s->find(id);
  if (st == nullptr || f->headers.cat != NGHTTP2_HCAT_RESPONSE || st->status < 200) {
    return 0;
  }
  s->events.push_back({st->tunnel ? Ev::response : Ev::connect_response, id, st->status});
  return 0;
}

int Http2Session::Impl::on_data(nghttp2_session* ng, std::uint8_t, std::int32_t sid, const std::uint8_t* data,
                           std::size_t len, void* ud) {
  auto* s = static_cast<Impl*>(ud);
  Stream* st = s->find(sid);
  if (st == nullptr || st->refused) {
    nghttp2_session_consume(ng, sid, len);
    return 0;
  }
  if (st->tunnel) {
    // The tunnel body is handled as soon as it is delivered.
    nghttp2_session_consume(ng, sid, len);
    if (!s->events.empty() && s->events.back().kind == Ev::body && s->events.back().id == sid) {
      s->events.back().bytes.insert(s->events.back().bytes.end(), data, data + len);
    } else {
      s->events.push_back({Ev::body, sid, 0, std::vector<std::uint8_t>(data, data + len)});
    }
    return 0;
  }
  st->unconsumed += len;
  if (!s->events.empty() && s->events.back().kind == Ev::data && s->events.back().id == sid) {
    s->events.back().bytes.insert(s->events.back().bytes.end(), data, data + len);
  } else {
    s->events.push_back({Ev::data, sid, 0, std::vector<std::uint8_t>(data, data + len)});
  }
  return 0;
}

int Http2Session::Impl::on_stream_close(nghttp2_session* ng, std::int32_t sid, std::uint32_t, void* ud) {
  auto* s = static_cast<Impl*>(ud);
  auto it = s->streams.find(sid);
  if (it == s->streams.end()) {
    return 0;
  }
  Stream& st = it->second;
  if (st.unconsumed > 0) {
    nghttp2_session_consume_connection(ng, st.unconsumed);
  }
  s->stream_bytes -= st.bytes;
  const bool was_tunnel = sid == s->tunnel || (st.tunnel && !s->is_server);
  const bool tcp = !st.tunnel;
  s->streams.erase(it);
  if (was_tunnel) {
    s->end_ready = true;
  } else if (tcp) {
    s->events.push_back({Ev::closed, sid});
  }
  return 0;
}

nghttp2_ssize Http2Session::Impl::read_body(nghttp2_session*, std::int32_t sid, std::uint8_t* buf, std::size_t len,
                                       std::uint32_t* flags, nghttp2_data_source*, void* ud) {
  auto* s = static_cast<Impl*>(ud);
  *flags = NGHTTP2_DATA_FLAG_NONE;
  Stream* st = s->find(sid);
  if (st == nullptr) {
    return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
  }
  // Scheduling: tunnel bytes go before any TCP stream's; TCP streams send one frame per turn while
  // others wait. nghttp2 alone would keep serving the first stream with data until it ran dry.
  if (!st->tunnel && st->bytes > 0 && (st->yield || s->tunnel_ready())) {
    st->yield = false;
    st->held = true;
    return NGHTTP2_ERR_DEFERRED;
  }
  std::size_t n = 0;
  while (n < len && !st->tx.empty()) {
    auto& c = st->tx.front();
    const std::size_t k = std::min(len - n, c.size() - st->front);
    std::memcpy(buf + n, c.data() + st->front, k);
    n += k;
    st->front += k;
    if (st->front == c.size()) {
      st->tx.pop_front();
      st->front = 0;
    }
  }
  st->bytes -= n;
  if (!st->tunnel) {
    s->stream_bytes -= n;
    st->yield = st->bytes > 0 && s->others_waiting(sid);
  } else {
    s->last_tunnel_data = n > 0;
  }
  if (st->tx.empty() && st->fin) {
    *flags |= NGHTTP2_DATA_FLAG_EOF;
    return static_cast<nghttp2_ssize>(n);
  }
  if (n == 0) {
    st->deferred = true;
    return NGHTTP2_ERR_DEFERRED;
  }
  return static_cast<nghttp2_ssize>(n);
}

void Http2Session::Impl::enqueue(Stream& s, std::int32_t id, std::span<const std::uint8_t> data) {
  s.tx.emplace_back(data.begin(), data.end());
  s.bytes += data.size();
  if (!s.tunnel) {
    stream_bytes += data.size();
  }
  kick(s, id);
}

// Puts held streams back in line (in id order, so turns rotate). False when none was held.
bool Http2Session::Impl::release() {
  bool any = false;
  for (auto& [id, st] : streams) {
    if (st.held) {
      st.held = false;
      any = true;
      nghttp2_session_resume_data(ng, id);
    }
  }
  return any;
}

// Tunnel bytes wait and can be sent now (the tunnel stream and the connection have window).
bool Http2Session::Impl::tunnel_ready() {
  Stream* t = tunnel >= 0 ? find(tunnel) : nullptr;
  return t != nullptr && t->bytes > 0 && t->provider &&
         nghttp2_session_get_stream_remote_window_size(ng, tunnel) > 0 &&
         nghttp2_session_get_remote_window_size(ng) > 0;
}

bool Http2Session::Impl::others_waiting(std::int32_t self) {
  for (const auto& [id, st] : streams) {
    if (id != self && !st.tunnel && st.bytes > 0 && st.provider &&
        nghttp2_session_get_stream_remote_window_size(ng, id) > 0) {
      return true;
    }
  }
  return false;
}

void Http2Session::Impl::kick(Stream& s, std::int32_t id) {
  if (s.deferred && s.provider) {
    s.deferred = false;
    nghttp2_session_resume_data(ng, id);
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
  nghttp2_data_provider2 dp{};
  dp.read_callback = Impl::read_body;
  const std::int32_t sid = nghttp2_submit_request2(impl->ng, nullptr, nva.data(), nva.size(), &dp, nullptr);
  if (sid < 0 || nghttp2_session_set_local_window_size(impl->ng, NGHTTP2_FLAG_NONE, sid,
                                                       static_cast<std::int32_t>(s.window)) != 0) {
    return fail(Errc::io);
  }
  impl->tunnel = sid;
  auto& st = impl->streams[sid];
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
  auto a = s.alive;
  if (n < 0) {
    // Let nghttp2 send its GOAWAY, then stop.
    s.events.clear();
    s.end_ready = false;
    if (!s.busy) {
      (void)s.flush();
    }
    if (*a) {
      s.ended = true;
    }
    return fail(Errc::malformed);
  }
  s.run();
  if (!*a) {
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
  Stream* st = s.tunnel >= 0 ? s.find(s.tunnel) : nullptr;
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

Result<std::int32_t> Http2Session::open(std::string_view authority) {
  auto& s = *impl_;
  if (s.ended || s.is_server) {
    return fail(Errc::closed);
  }
  const std::array<nghttp2_nv, 2> nva = {make_nv(":method", "CONNECT"), make_nv(":authority", authority)};
  nghttp2_data_provider2 dp{};
  dp.read_callback = Impl::read_body;
  const std::int32_t sid = nghttp2_submit_request2(s.ng, nullptr, nva.data(), nva.size(), &dp, nullptr);
  if (sid < 0) {
    return fail(Errc::rejected);
  }
  auto& st = s.streams[sid];
  st.provider = true;
  s.run();
  return sid;
}

void Http2Session::accept(std::int32_t id) {
  auto& s = *impl_;
  Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->open || !s.is_server) {
    return;
  }
  st->open = true;
  st->provider = true;
  const std::array<nghttp2_nv, 1> nva = {make_nv(":status", "200")};
  nghttp2_data_provider2 dp{};
  dp.read_callback = Impl::read_body;
  if (nghttp2_submit_response2(s.ng, id, nva.data(), nva.size(), &dp) != 0) {
    nghttp2_submit_rst_stream(s.ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_INTERNAL_ERROR);
  }
  s.run();
}

void Http2Session::refuse(std::int32_t id, int status) {
  auto& s = *impl_;
  Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->open || !s.is_server) {
    return;
  }
  st->refused = true;
  const auto text = std::to_string(status);
  const std::array<nghttp2_nv, 1> nva = {make_nv(":status", text)};
  if (nghttp2_submit_response2(s.ng, id, nva.data(), nva.size(), nullptr) != 0) {
    nghttp2_submit_rst_stream(s.ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_REFUSED_STREAM);
  }
  s.run();
}

bool Http2Session::write(std::int32_t id, std::span<const std::uint8_t> data) {
  auto& s = *impl_;
  Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->fin || st->refused) {
    return false;
  }
  if (!data.empty()) {
    if (s.settings.stream_padding) {
      const std::size_t pad = s.settings.stream_padding(st->writes, data.size());
      Stream* t = s.tunnel >= 0 ? s.find(s.tunnel) : nullptr;
      const std::size_t tsz = varint::size_of(s.settings.padding_type);
      if (t != nullptr && pad > tsz + 8) {
        // The longest length field that fits; the capsule may come out a byte or two short of pad.
        std::size_t len = pad - tsz - 8;
        for (std::size_t lsz : {1u, 2u, 4u}) {
          if (varint::size_of(pad - tsz - lsz) == lsz) {
            len = pad - tsz - lsz;
            break;
          }
        }
        std::vector<std::uint8_t> cap(tsz + varint::size_of(len) + len, 0);
        auto a = varint::encode(s.settings.padding_type, cap);
        auto b = varint::encode(len, std::span(cap).subspan(a ? *a : 0));
        if (a && b) {
          s.enqueue(*t, s.tunnel, cap);
        }
      }
    }
    ++st->writes;
    s.enqueue(*st, id, data);
  }
  const bool more = !s.over(*st);
  if (!more) {
    st->blocked = true;
  }
  s.run();
  return more;
}

void Http2Session::finish(std::int32_t id) {
  auto& s = *impl_;
  Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->fin) {
    return;
  }
  st->fin = true;
  s.kick(*st, id);
  s.run();
}

void Http2Session::reset(std::int32_t id) {
  auto& s = *impl_;
  Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel) {
    return;
  }
  nghttp2_submit_rst_stream(s.ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_CANCEL);
  s.run();
}

void Http2Session::consumed(std::int32_t id, std::size_t n) {
  auto& s = *impl_;
  Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || n == 0) {
    return;
  }
  n = std::min(n, st->unconsumed);
  st->unconsumed -= n;
  nghttp2_session_consume(s.ng, id, n);
  s.run();
}

std::size_t Http2Session::streams() const noexcept {
  std::size_t n = 0;
  for (const auto& [id, st] : impl_->streams) {
    n += st.tunnel ? 0 : 1;
  }
  return n;
}

std::size_t Http2Session::stream_bytes_queued() const noexcept { return impl_->stream_bytes; }

}
