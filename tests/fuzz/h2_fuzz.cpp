#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "core/h2/h2.hpp"

// Bytes from the peer into a server session, in two parts so split frames are covered too. CONNECT
// streams are accepted or refused by id parity; their data is acknowledged, written to (with padding
// on the tunnel stream) and finished.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  namespace h2 = roommate::core::h2;
  std::unique_ptr<h2::Http2Session> s;
  h2::Http2Callbacks cb;
  // A carrier with a varying backlog: the session holds frames back, schedules the tunnel first and
  // lets streams take turns.
  std::size_t held = 0;
  const std::size_t cap = size > 1 ? std::size_t{data[1]} * 512 : 0;
  cb.send = [&held](std::span<const std::uint8_t> b) { held += b.size(); };
  cb.send_room = [&held, cap]() -> std::size_t { return cap == 0 ? SIZE_MAX : (held < cap ? cap - held : 0); };
  cb.on_request = [](const h2::Http2Request& r) { return r.path == h2::connect_ip_path; };
  cb.on_body = [](std::span<const std::uint8_t>) {};
  roommate::core::StreamHandlers on;
  on.on_connect = [&s](roommate::core::StreamId id, std::string_view) {
    if (id % 4 == 1) {
      s->accept(id);
    } else {
      s->refuse(id, 403);
    }
  };
  on.on_data = [&s](roommate::core::StreamId id, std::span<const std::uint8_t> d) {
    s->consumed(id, d.size());
    s->write(id, d);
  };
  on.on_fin = [&s](roommate::core::StreamId id) { s->finish(id); };
  // Stream padding as the REALITY server sets it: amounts from 0 to past a full frame, chosen by the
  // input so the capsule length field takes every size.
  h2::Http2Settings hs;
  const std::size_t pad_seed = size > 0 ? data[0] : 0;
  hs.stream_padding = [pad_seed](std::size_t index, std::size_t n) -> std::size_t {
    return ((index + 1) * (pad_seed + 1) * 131 + n) % 20000;
  };
  auto r = h2::Http2Session::server(std::move(cb), std::move(hs));
  if (!r) {
    return 0;
  }
  s = std::move(*r);
  s->set_handlers(std::move(on));
  const std::size_t half = size / 2;
  if (s->feed(std::span(data, half))) {
    (void)s->send(std::span(data, half));
    held = 0;
    s->resume();
    (void)s->feed(std::span(data + half, size - half));
    held = 0;
    s->resume();
  }
  return 0;
}
