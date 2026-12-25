#include "callbacks.hpp"

namespace roommate::core::h2 {

namespace {

Http2Session::Impl& of(void* user) { return *static_cast<Http2Session::Impl*>(user); }

std::string_view view(const std::uint8_t* p, std::size_t n) { return {reinterpret_cast<const char*>(p), n}; }

int begin_headers(nghttp2_session*, const nghttp2_frame* f, void* u) {
  if (f->hd.type == NGHTTP2_HEADERS) {
    of(u).request = {};
  }
  return 0;
}

int header(nghttp2_session*, const nghttp2_frame* f, const std::uint8_t* name, std::size_t namelen,
           const std::uint8_t* value, std::size_t valuelen, std::uint8_t, void* u) {
  if (f->hd.type == NGHTTP2_HEADERS) {
    of(u).on_header(f->headers, view(name, namelen), view(value, valuelen));
  }
  return 0;
}

int frame_recv(nghttp2_session*, const nghttp2_frame* f, void* u) {
  if (f->hd.type == NGHTTP2_DATA || f->hd.type == NGHTTP2_HEADERS) {
    if ((f->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0) {
      of(u).on_fin(f->hd.stream_id);
    }
  }
  if (f->hd.type == NGHTTP2_HEADERS) {
    of(u).on_headers(f->headers);
  }
  return 0;
}

int data_chunk_recv(nghttp2_session*, std::uint8_t, std::int32_t sid, const std::uint8_t* data, std::size_t len,
                    void* u) {
  of(u).on_data(sid, {data, len});
  return 0;
}

int stream_close(nghttp2_session*, std::int32_t sid, std::uint32_t, void* u) {
  of(u).on_closed(sid);
  return 0;
}

int frame_send(nghttp2_session*, const nghttp2_frame* f, void* u) {
  if (f->hd.type == NGHTTP2_HEADERS) {
    of(u).on_headers_sent(f->hd.stream_id);
  }
  return 0;
}

nghttp2_ssize read_body(nghttp2_session*, std::int32_t sid, std::uint8_t* buf, std::size_t len, std::uint32_t* flags,
                        nghttp2_data_source*, void* u) {
  return of(u).read(sid, {buf, len}, *flags);
}

}

void set_callbacks(nghttp2_session_callbacks* c) {
  nghttp2_session_callbacks_set_on_begin_headers_callback(c, begin_headers);
  nghttp2_session_callbacks_set_on_header_callback(c, header);
  nghttp2_session_callbacks_set_on_frame_recv_callback(c, frame_recv);
  nghttp2_session_callbacks_set_on_data_chunk_recv_callback(c, data_chunk_recv);
  nghttp2_session_callbacks_set_on_stream_close_callback(c, stream_close);
  nghttp2_session_callbacks_set_on_frame_send_callback(c, frame_send);
}

nghttp2_data_provider2 body_provider() {
  nghttp2_data_provider2 p{};
  p.read_callback = read_body;
  return p;
}

}
