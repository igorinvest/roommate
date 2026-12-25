#include "core/tunnel/tunnel.hpp"

namespace roommate::core {

Tunnel::Tunnel(TunnelCallbacks cb, std::shared_ptr<TrafficShaping> shaping)
    : cb_(std::move(cb)), shaping_(shaping ? std::move(shaping) : make_shaping_off()) {}

void Tunnel::set_pipe(Pipe* pipe) {
  pipe_ = pipe;
  if (pipe_ != nullptr) {
    pipe_->set_batch_shaper([s = shaping_](std::size_t n) { return s->batch_padding(n); });
  }
}

bool Tunnel::send_packet(std::span<const std::uint8_t> pkt) {
  if (pipe_ == nullptr || pkt.empty() || pkt.size() > 65535) {
    ++stats_.dropped_out;
    return false;
  }
  std::size_t pad = 0;
  if (auto meta = packet::inspect(pkt)) {
    pad = shaping_->padding_for(*meta, Direction::to_peer);
  }
  if (!pipe_->send_packet(pkt, pad)) {
    ++stats_.dropped_out;
    return false;
  }
  ++stats_.packets_out;
  stats_.bytes_out += pkt.size();
  return true;
}

void Tunnel::send_address_assign(std::span<const capsule::AssignedAddress> addrs) {
  if (pipe_ == nullptr) {
    return;
  }
  std::vector<std::uint8_t> out;
  capsule::append_address_assign(out, addrs);
  pipe_->send_control(out);
}

void Tunnel::send_routes(std::span<const capsule::IpRange> ranges) {
  if (pipe_ == nullptr) {
    return;
  }
  std::vector<std::uint8_t> out;
  capsule::append_route_advertisement(out, ranges);
  pipe_->send_control(out);
}

Status Tunnel::on_message(std::span<const std::uint8_t> msg) {
  if (auto s = capsule::validate(msg); !s) {
    ++stats_.malformed;
    return s;
  }
  return capsule::for_each(msg, [this](capsule::View c) { return on_capsule(c); });
}

Status Tunnel::on_capsule(capsule::View c) {
  switch (static_cast<capsule::Type>(c.type)) {
    case capsule::Type::datagram:
      return on_datagram(c.value);
    case capsule::Type::address_assign: {
      auto a = capsule::decode_address_assign(c.value);
      if (!a) {
        ++stats_.malformed;
        return fail(a.error());
      }
      if (cb_.on_address_assign) {
        cb_.on_address_assign(std::move(*a));
      }
      return {};
    }
    case capsule::Type::route_advertisement: {
      auto r = capsule::decode_route_advertisement(c.value);
      if (!r) {
        ++stats_.malformed;
        return fail(r.error());
      }
      if (cb_.on_routes) {
        cb_.on_routes(std::move(*r));
      }
      return {};
    }
    default:
      return {};
  }
}

Status Tunnel::on_datagram(std::span<const std::uint8_t> payload) {
  auto pkt = capsule::decode_datagram_payload(payload);
  if (!pkt) {
    ++stats_.dropped_in;
    return {};
  }
  if (pkt->empty()) {
    ++stats_.dropped_in;
    return {};
  }
  if (auto meta = packet::inspect(*pkt)) {
    shaping_->observe(*meta, Direction::from_peer);
  }
  ++stats_.packets_in;
  stats_.bytes_in += pkt->size();
  if (cb_.on_packet) {
    cb_.on_packet(*pkt);
  }
  return {};
}

WsPipe::WsPipe(Loop& loop, SendFn send, std::uint64_t padding_type, std::size_t flush_bytes)
    : send_(std::move(send)), padding_type_(padding_type), flush_bytes_(flush_bytes), timer_(loop) {
  buf_.reserve(flush_bytes_ + 2048);
}

WsPipe::~WsPipe() = default;

void WsPipe::send_control(std::span<const std::uint8_t> capsules) {
  flush();
  send_(capsules);
}

bool WsPipe::send_packet(std::span<const std::uint8_t> pkt, std::size_t padding) {
  capsule::append_datagram(buf_, pkt);
  if (padding > 0) {
    capsule::append_padding(buf_, padding_type_, padding);
  }
  if (buf_.size() >= flush_bytes_) {
    flush();
  } else if (!armed_) {
    armed_ = true;
    timer_.start(std::chrono::milliseconds{0}, [this] {
      armed_ = false;
      flush();
    });
  }
  return true;
}

void WsPipe::flush() {
  if (buf_.empty()) {
    return;
  }
  if (shaper_) {
    if (const auto extra = shaper_(buf_.size()); extra > 0) {
      const auto head = varint::size_of(padding_type_) + varint::size_of(extra);
      if (extra > head) {
        capsule::append_padding(buf_, padding_type_, extra - head);
      }
    }
  }
  (void)send_(buf_);
  buf_.clear();
}

}
