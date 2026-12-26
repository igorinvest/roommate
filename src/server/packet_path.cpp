#include "server/packet_path.hpp"

#include <algorithm>
#include <cerrno>

#include <unistd.h>

#include "core/wire/packet.hpp"
#include "server/server_core.hpp"

namespace roommate::server {

namespace packet = core::packet;
using core::fail;
using log::Event;
using log::Field;
using log::Level;

namespace {

// Packets read in one go, so that a busy interface does not hold up the connections.
constexpr int read_batch = 64;
constexpr std::uint16_t dns_port = 53;

}

core::Status PacketPath::open() {
  const auto& settings = server_.settings();
  const TunRequest request{settings.tun_name, core::Ipv4Prefix{settings.gateway(), settings.pool.len},
                           settings.ipv6 ? std::optional(core::Ipv6Prefix{address6(settings.gateway()), pool6.len})
                                         : std::nullopt,
                           settings.mtu};
  auto fd = server_.hooks().net->open_tun(request);
  if (!fd) {
    server_.log(Level::error, Event::setup_failed, {{Field::code, fd.error()}});
    return fail(fd.error());
  }
  fd_ = *fd;
  server_.log(Level::info, Event::tun_opened, {{Field::name, settings.tun_name}, {Field::mtu, settings.mtu}});
  auto poll = core::Poll::readable(server_.loop(), fd_, [this](int status) { on_readable(status); });
  if (!poll) {
    close();
    return fail(poll.error());
  }
  poll_ = std::move(*poll);
  return {};
}

void PacketPath::close() {
  if (fd_ >= 0) {
    server_.hooks().net->close_tun(fd_);
    fd_ = -1;
  }
}

void PacketPath::from_client(Session& s, std::span<const std::uint8_t> pkt) {
  const auto src = packet::src(pkt);
  const auto dst = packet::dst(pkt);
  // A client can send IPv6 whatever it was told.
  const bool own = src && (src->is_v4() ? *src == s.ip : s.ipv6 && *src == address6(s.ip));
  if (!own || !dst || fd_ < 0) {
    server_.counters().dropped.add();
    return;
  }
  if (server_.routing().listed() && *dst == server_.settings().gateway()) {
    to_gateway(s, pkt);
    return;
  }
  const auto real = server_.rules().destination(s, *dst);
  if (!real) {
    server_.counters().dropped_policy.add();
    // An app may remember an address from before a restart: it must look the name up again now, not
    // wait for an answer that never comes.
    if (server_.rules().placeholder(*dst)) {
      if (const auto refusal = packet::refusal(pkt); !refusal.empty()) {
        (void)s.tunnel->send_packet(refusal);
      }
    }
    return;
  }
  if (*real != *dst) {
    if (pkt.size() > rewrite_buffer_.size()) {
      server_.counters().dropped_policy.add();
      return;
    }
    std::copy(pkt.begin(), pkt.end(), rewrite_buffer_.begin());
    const auto rewritten = std::span(rewrite_buffer_).first(pkt.size());
    if (!packet::set_dst(rewritten, *real)) {
      server_.counters().dropped_policy.add();
      return;
    }
    pkt = rewritten;
  }
  if (!server_.rules().packet(pkt)) {
    server_.counters().dropped_policy.add();
    return;
  }
  to_internet(pkt);
}

// The gateway answers DNS and nothing else.
void PacketPath::to_gateway(Session& s, std::span<const std::uint8_t> pkt) {
  const auto udp = packet::udp_v4(pkt);
  if (!udp || udp->dst_port != dns_port) {
    server_.counters().dropped_policy.add();
    return;
  }
  server_.dns().query(DnsClient{s.id, s.user_id, s.ip, &s.selection, s.ipv6}, *udp);
}

void PacketPath::to_internet(std::span<const std::uint8_t> pkt) {
  if (::write(fd_, pkt.data(), pkt.size()) < 0) {
    server_.counters().dropped.add();
    return;
  }
  server_.counters().tun_packets_out.add();
  server_.counters().tun_bytes_out.add(pkt.size());
}

void PacketPath::on_readable(int status) {
  if (status < 0) {
    server_.log(Level::warn, Event::tun_read_error, {{Field::code, status}});
    return;
  }
  for (int i = 0; i < read_batch; ++i) {
    const auto n = ::read(fd_, read_buffer_.data(), read_buffer_.size());
    if (n <= 0) {
      if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        server_.log(Level::warn, Event::tun_read_error, {{Field::code, errno}});
      }
      return;
    }
    from_internet(std::span(read_buffer_).first(static_cast<std::size_t>(n)));
  }
}

void PacketPath::from_internet(std::span<std::uint8_t> pkt) {
  server_.counters().tun_packets_in.add();
  server_.counters().tun_bytes_in.add(pkt.size());
  const auto src = packet::src(pkt);
  const auto dst = packet::dst(pkt);
  Session* s = dst ? server_.sessions().find(*dst) : nullptr;
  if (s == nullptr) {
    server_.counters().dropped.add();
    return;
  }
  // The app knows the website by its placeholder address: the answer must come from there.
  if (server_.routing().listed() && server_.dns().has_fakes() && src && !s->selection.allowed.contains(*src)) {
    if (const auto placeholder = server_.dns().fake_for(s->user_id, *src)) {
      packet::set_src(pkt, *placeholder);
    }
  }
  if (!s->tunnel->send_packet(pkt)) {
    server_.counters().dropped.add();
  }
}

void PacketPath::to_client(core::Ipv4 client, std::span<const std::uint8_t> pkt) {
  Session* s = server_.sessions().find(client);
  if (pkt.empty() || s == nullptr || !s->tunnel->send_packet(pkt)) {
    server_.counters().dropped.add();
  }
}

}
