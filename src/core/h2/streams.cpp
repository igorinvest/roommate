// The streams of a session: whose bytes go next, how much each may hold, and what the owner of the TCP streams
// calls (StreamCarrier).

#include "callbacks.hpp"
#include "session_impl.hpp"

#include "core/base/varint.hpp"

namespace roommate::core::h2 {

// The large window for the tunnel, the stream's share for a TCP stream.
void Http2Session::Impl::open_window(std::int32_t id) {
  Http2Stream* st = find(id);
  if (st == nullptr) {
    return;
  }
  std::size_t size = settings.window;
  if (!st->tunnel) {
    (void)st->window.open(settings.receive, held(id, std::chrono::steady_clock::now()));
    size = st->window.size();
  }
  if (nghttp2_session_set_local_window_size(ng, NGHTTP2_FLAG_NONE, id, static_cast<std::int32_t>(size)) != 0) {
    end_ready = true;
  }
}

nghttp2_ssize Http2Session::Impl::read(std::int32_t id, std::span<std::uint8_t> buf, std::uint32_t& flags) {
  flags = NGHTTP2_DATA_FLAG_NONE;
  Http2Stream* st = find(id);
  if (st == nullptr) {
    return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
  }
  // Scheduling: tunnel bytes go before any TCP stream's; TCP streams send one frame per turn while
  // others wait. nghttp2 alone would keep serving the first stream with data until it ran dry.
  if (!st->tunnel && st->bytes > 0 && (st->yield || tunnel_ready())) {
    st->yield = false;
    st->held = true;
    return NGHTTP2_ERR_DEFERRED;
  }
  std::size_t n = 0;
  while (n < buf.size() && !st->tx.empty()) {
    auto& c = st->tx.front();
    const std::size_t k = std::min(buf.size() - n, c.size() - st->front);
    std::memcpy(buf.data() + n, c.data() + st->front, k);
    n += k;
    st->front += k;
    if (st->front == c.size()) {
      st->tx.pop_front();
      st->front = 0;
    }
  }
  st->bytes -= n;
  if (!st->tunnel) {
    stream_bytes -= n;
    st->yield = st->bytes > 0 && others_waiting(id);
  } else {
    last_tunnel_data = n > 0;
  }
  if (st->tx.empty() && st->fin) {
    flags |= NGHTTP2_DATA_FLAG_EOF;
    return static_cast<nghttp2_ssize>(n);
  }
  if (n == 0) {
    st->deferred = true;
    return NGHTTP2_ERR_DEFERRED;
  }
  return static_cast<nghttp2_ssize>(n);
}

void Http2Session::Impl::enqueue(Http2Stream& s, std::int32_t id, std::span<const std::uint8_t> data) {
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
  Http2Stream* t = tunnel >= 0 ? find(tunnel) : nullptr;
  return t != nullptr && t->bytes > 0 && t->provider && nghttp2_session_get_stream_remote_window_size(ng, tunnel) > 0 &&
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

void Http2Session::Impl::kick(Http2Stream& s, std::int32_t id) {
  if (s.deferred && s.provider) {
    s.deferred = false;
    nghttp2_session_resume_data(ng, id);
  }
}

void Http2Session::set_handlers(StreamHandlers handlers) { impl_->handlers = std::move(handlers); }

Result<StreamId> Http2Session::open(std::string_view authority) {
  auto& s = *impl_;
  if (s.ended || s.is_server) {
    return fail(Errc::closed);
  }
  const std::array<nghttp2_nv, 2> nva = {make_nv(":method", "CONNECT"), make_nv(":authority", authority)};
  const nghttp2_data_provider2 dp = body_provider();
  const std::int32_t sid = nghttp2_submit_request2(s.ng, nullptr, nva.data(), nva.size(), &dp, nullptr);
  if (sid < 0) {
    return fail(Errc::rejected);
  }
  auto& st = s.add(sid);
  st.provider = true;
  s.run();
  return sid;
}

void Http2Session::accept(StreamId stream) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->open || !s.is_server) {
    return;
  }
  st->open = true;
  st->provider = true;
  const std::array<nghttp2_nv, 1> nva = {make_nv(":status", "200")};
  const nghttp2_data_provider2 dp = body_provider();
  if (nghttp2_submit_response2(s.ng, id, nva.data(), nva.size(), &dp) != 0) {
    nghttp2_submit_rst_stream(s.ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_INTERNAL_ERROR);
  }
  s.run();
}

void Http2Session::refuse(StreamId stream, int status) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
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

void Http2Session::answer(StreamId stream, const Http2Answer& a) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->open || st->refused || !s.is_server) {
    return;
  }
  // What the client still sends is of no use to anyone.
  st->refused = true;
  const auto status = std::to_string(a.status);
  std::vector<nghttp2_nv> nva = {make_nv(":status", status)};
  for (const auto& [name, value] : a.headers) {
    nva.push_back(make_nv(name, value));
  }
  const nghttp2_data_provider2 dp = body_provider();
  const bool body = !a.body.empty() && st->request.method != "HEAD";
  if (body) {
    st->provider = true;
    st->fin = true;
    s.enqueue(*st, id, std::span(reinterpret_cast<const std::uint8_t*>(a.body.data()), a.body.size()));
  }
  if (nghttp2_submit_response2(s.ng, id, nva.data(), nva.size(), body ? &dp : nullptr) != 0) {
    nghttp2_submit_rst_stream(s.ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_INTERNAL_ERROR);
  }
  s.run();
}

void Http2Session::goaway() {
  if (!impl_->ended) {
    nghttp2_submit_goaway(impl_->ng, NGHTTP2_FLAG_NONE, nghttp2_session_get_last_proc_stream_id(impl_->ng),
                          NGHTTP2_NO_ERROR, nullptr, 0);
    impl_->run();
  }
}

bool Http2Session::write(StreamId stream, std::span<const std::uint8_t> data) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->fin || st->refused) {
    return false;
  }
  if (!data.empty()) {
    if (s.settings.stream_padding) {
      const std::size_t pad = s.settings.stream_padding(st->writes, data.size());
      Http2Stream* t = s.tunnel >= 0 ? s.find(s.tunnel) : nullptr;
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
  if (st->bytes > s.queue_limit(*st)) {
    st->blocked = true;
  }
  // What was just queued may leave at once: then the answer is yes, as on_writable has been called
  // already and won't be again.
  const auto alive = s.lifetime.watch();
  s.run();
  if (!alive) {
    return false;
  }
  st = s.find(id);
  return st != nullptr && !st->blocked;
}

void Http2Session::finish(StreamId stream) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || st->fin) {
    return;
  }
  st->fin = true;
  s.kick(*st, id);
  s.run();
}

void Http2Session::reset(StreamId stream) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel) {
    return;
  }
  nghttp2_submit_rst_stream(s.ng, NGHTTP2_FLAG_NONE, id, NGHTTP2_CANCEL);
  s.run();
}

void Http2Session::consumed(StreamId stream, std::size_t n) {
  const auto id = static_cast<std::int32_t>(stream);
  auto& s = *impl_;
  Http2Stream* st = s.find(id);
  if (s.ended || st == nullptr || st->tunnel || n == 0) {
    return;
  }
  const auto& limits = s.settings.receive;
  n = std::min(n, st->window.unread());
  const std::size_t before = st->window.size();
  const auto now = std::chrono::steady_clock::now();
  (void)st->window.taken(n, now, limits, [&] { return s.held(id, now); });
  nghttp2_session_consume_stream(s.ng, id, n);
  if (st->window.size() != before) {
    nghttp2_session_set_local_window_size(s.ng, NGHTTP2_FLAG_NONE, id, static_cast<std::int32_t>(st->window.size()));
  }
  if (const auto back = s.unread.taken(n, limits.total); back > 0) {
    nghttp2_session_consume_connection(s.ng, back);
  }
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
