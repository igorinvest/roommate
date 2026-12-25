#include "server/fronts/h2_link.hpp"

#include <algorithm>

#include "server/server_core.hpp"
#include "server/sessions/logins.hpp"

namespace roommate::server {

class H2Pipe final : public core::Pipe {
public:
  H2Pipe(core::Loop& loop, H2Link* link, std::uint64_t padding_type)
      : link_(link),
        batch_(
            loop, [this](std::span<const std::uint8_t> m) { return link_ != nullptr && link_->write_app(m); },
            padding_type) {}

  void send_control(std::span<const std::uint8_t> capsules) override { batch_.send_control(capsules); }
  bool send_packet(std::span<const std::uint8_t> pkt, std::size_t padding) override {
    return batch_.send_packet(pkt, padding);
  }
  void set_batch_shaper(std::function<std::size_t(std::size_t)> f) override { batch_.set_batch_shaper(std::move(f)); }
  void detach() noexcept { link_ = nullptr; }

private:
  H2Link* link_;
  core::WsPipe batch_;
};

H2Link::H2Link(ServerCore& server, std::uint64_t control_type)
    : server_(server),
      control_type_(control_type),
      reader_(std::max<std::size_t>(server.settings().max_message, core::capsule::max_capsule_value)) {}

H2Link::~H2Link() = default;

void H2Link::send_text(std::string_view json) {
  std::vector<std::uint8_t> out;
  core::capsule::append_header(out, control_type_, json.size());
  out.insert(out.end(), json.begin(), json.end());
  (void)write_app(out);
}

std::unique_ptr<core::Pipe> H2Link::make_pipe() {
  auto p = std::make_unique<H2Pipe>(server_.loop(), this, server_.settings().padding_type);
  pipe_ = p.get();
  return p;
}

void H2Link::detach_pipe() {
  if (pipe_ != nullptr) {
    pipe_->detach();
    pipe_ = nullptr;
  }
}

bool H2Link::streams() const { return server_.settings().streams.enabled; }

bool H2Link::write_app(std::span<const std::uint8_t> bytes) {
  if (!carrier_usable() || !h2_ || carrier_queued() + h2_->queued() > server_.settings().max_backpressure) {
    return false;
  }
  return h2_->send(bytes);
}

bool H2Link::start_h2() {
  core::h2::Http2Callbacks cb;
  cb.send = [this](std::span<const std::uint8_t> out) { carrier_send(out); };
  cb.send_room = [this] { return carrier_room(); };
  cb.on_request = [](const core::h2::Http2Request& r) { return r.path == core::h2::connect_ip_path; };
  cb.on_body = [this](std::span<const std::uint8_t> body) { on_body(body); };
  cb.on_end = [this] {
    if (carrier_usable()) {
      carrier_fail();
    }
  };
  relay_ = std::make_unique<StreamRelay>(
      server_, [this]() -> Session* { return state == ConnState::tunnel ? session : nullptr; });
  core::h2::Http2Settings hs;
  hs.padding_type = server_.settings().padding_type;
  hs.stream_padding = [this](std::size_t index, std::size_t n) -> std::size_t {
    return state == ConnState::tunnel && session != nullptr && session->tunnel
               ? session->tunnel->shaping().stream_padding(index, n)
               : 0;
  };
  auto s = core::h2::Http2Session::server(std::move(cb), hs);
  if (!s) {
    return false;
  }
  h2_ = std::move(*s);
  relay_->bind(*h2_);
  return true;
}

std::size_t H2Link::carrier_room() const {
  const auto q = carrier_queued();
  return q < core::h2::carrier_backlog ? core::h2::carrier_backlog - q : 0;
}

void H2Link::carrier_drained() {
  if (h2_ && carrier_usable() && carrier_queued() < core::h2::carrier_backlog / 2) {
    h2_->resume();
  }
}

bool H2Link::feed(std::span<const std::uint8_t> in) { return h2_ && h2_->feed(in); }

void H2Link::close_streams() {
  if (relay_) {
    relay_->close_all();
  }
}

void H2Link::on_body(std::span<const std::uint8_t> body) {
  if (!carrier_usable()) {
    return;
  }
  auto st = reader_.feed(body, [this](core::capsule::View v, std::span<const std::uint8_t> raw) -> core::Status {
    if (v.type == control_type_) {
      server_.logins().on_text(*this, std::string_view(reinterpret_cast<const char*>(v.value.data()), v.value.size()));
    } else {
      server_.logins().on_binary(*this, raw);
    }
    if (!carrier_usable()) {
      return core::fail(core::Errc::closed);
    }
    return {};
  });
  if (!st && carrier_usable()) {
    carrier_fail();
  }
}

}
