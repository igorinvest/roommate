#include "core/wire/packet.hpp"

#include <algorithm>

namespace roommate::core::packet {

namespace {

std::uint16_t be16(std::span<const std::uint8_t> p, std::size_t off) {
  return static_cast<std::uint16_t>((p[off] << 8) | p[off + 1]);
}

std::uint32_t be32(std::span<const std::uint8_t> p, std::size_t off) {
  return (std::uint32_t{p[off]} << 24) | (std::uint32_t{p[off + 1]} << 16) | (std::uint32_t{p[off + 2]} << 8) |
         p[off + 3];
}

}

std::optional<Meta> inspect(std::span<const std::uint8_t> pkt) noexcept {
  if (pkt.empty()) {
    return std::nullopt;
  }
  Meta m;
  m.version = pkt[0] >> 4;
  m.size = pkt.size();
  std::size_t l4 = 0;
  if (m.version == 4) {
    if (pkt.size() < 20) {
      return std::nullopt;
    }
    const std::size_t ihl = std::size_t{pkt[0] & 0x0fu} * 4;
    if (ihl < 20 || pkt.size() < ihl) {
      return std::nullopt;
    }
    m.protocol = pkt[9];
    l4 = ihl;
    if ((be16(pkt, 6) & 0x1fffu) != 0) {
      m.header_size = ihl;
      m.payload_size = pkt.size() - ihl;
      return m;
    }
  } else if (m.version == 6) {
    if (pkt.size() < 40) {
      return std::nullopt;
    }
    m.protocol = pkt[6];
    l4 = 40;
  } else {
    return std::nullopt;
  }
  if (m.protocol == proto_tcp && pkt.size() >= l4 + 20) {
    const std::size_t doff = std::size_t{static_cast<std::uint8_t>(pkt[l4 + 12] >> 4)} * 4;
    m.src_port = be16(pkt, l4);
    m.dst_port = be16(pkt, l4 + 2);
    m.tcp_flags = pkt[l4 + 13];
    m.header_size = l4 + doff;
    m.payload_size = pkt.size() > m.header_size ? pkt.size() - m.header_size : 0;
    if (m.payload_size >= 6 && m.header_size + 6 <= pkt.size()) {
      const auto p = pkt.subspan(m.header_size);
      m.payload_starts_tls_handshake = p[0] == 0x16 && p[1] == 0x03 && p[5] == 0x01;
    }
  } else if (m.protocol == proto_udp && pkt.size() >= l4 + 8) {
    m.src_port = be16(pkt, l4);
    m.dst_port = be16(pkt, l4 + 2);
    m.header_size = l4 + 8;
    m.payload_size = pkt.size() - m.header_size;
  } else {
    m.header_size = l4;
    m.payload_size = pkt.size() - l4;
  }
  return m;
}

std::optional<Ipv4> src_v4(std::span<const std::uint8_t> pkt) noexcept {
  if (pkt.size() < 20 || (pkt[0] >> 4) != 4) {
    return std::nullopt;
  }
  return Ipv4{be32(pkt, 12)};
}

std::optional<Ipv4> dst_v4(std::span<const std::uint8_t> pkt) noexcept {
  if (pkt.size() < 20 || (pkt[0] >> 4) != 4) {
    return std::nullopt;
  }
  return Ipv4{be32(pkt, 16)};
}

std::optional<std::uint16_t> dst_port_v4(std::span<const std::uint8_t> pkt) noexcept {
  if (pkt.size() < 20 || (pkt[0] >> 4) != 4 || (pkt[9] != proto_tcp && pkt[9] != proto_udp) ||
      (be16(pkt, 6) & 0x1fffu) != 0) {
    return std::nullopt;
  }
  const std::size_t l4 = std::size_t{pkt[0] & 0x0fu} * 4;
  if (l4 < 20 || pkt.size() < l4 + 4) {
    return std::nullopt;
  }
  return be16(pkt, l4 + 2);
}

}

namespace roommate::core::packet {

namespace {

std::uint16_t fold(std::uint32_t sum) noexcept {
  while ((sum >> 16) != 0) {
    sum = (sum & 0xffffu) + (sum >> 16);
  }
  return static_cast<std::uint16_t>(sum);
}

std::uint16_t get16(std::span<const std::uint8_t> p, std::size_t off) noexcept {
  return static_cast<std::uint16_t>((p[off] << 8) | p[off + 1]);
}

void set16(std::span<std::uint8_t> p, std::size_t off, std::uint16_t v) noexcept {
  p[off] = static_cast<std::uint8_t>(v >> 8);
  p[off + 1] = static_cast<std::uint8_t>(v);
}

std::uint16_t adjust(std::uint16_t check, std::uint32_t from, std::uint32_t to) noexcept {
  std::uint32_t sum = static_cast<std::uint16_t>(~check);
  sum += static_cast<std::uint16_t>(~(from >> 16));
  sum += static_cast<std::uint16_t>(~from);
  sum += static_cast<std::uint16_t>(to >> 16);
  sum += static_cast<std::uint16_t>(to);
  return static_cast<std::uint16_t>(~fold(sum));
}

bool set_addr(std::span<std::uint8_t> pkt, std::size_t at, Ipv4 addr) noexcept {
  if (pkt.size() < 20 || (pkt[0] >> 4) != 4) {
    return false;
  }
  const std::size_t ihl = std::size_t{pkt[0] & 0x0fu} * 4;
  if (ihl < 20 || pkt.size() < ihl) {
    return false;
  }
  const std::uint32_t from = (std::uint32_t{get16(pkt, at)} << 16) | get16(pkt, at + 2);
  const std::uint32_t to = addr.value;
  set16(pkt, 10, adjust(get16(pkt, 10), from, to));
  set16(pkt, at, static_cast<std::uint16_t>(to >> 16));
  set16(pkt, at + 2, static_cast<std::uint16_t>(to));
  if ((get16(pkt, 6) & 0x1fffu) != 0) {
    return true;
  }
  const std::uint8_t proto = pkt[9];
  if (proto == proto_tcp && pkt.size() >= ihl + 18) {
    set16(pkt, ihl + 16, adjust(get16(pkt, ihl + 16), from, to));
  } else if (proto == proto_udp && pkt.size() >= ihl + 8) {
    const auto check = get16(pkt, ihl + 6);
    if (check != 0) {
      const auto fresh = adjust(check, from, to);
      set16(pkt, ihl + 6, fresh == 0 ? 0xffff : fresh);
    }
  }
  return true;
}

std::uint32_t sum_bytes(std::span<const std::uint8_t> p, std::uint32_t sum) noexcept {
  std::size_t i = 0;
  for (; i + 1 < p.size(); i += 2) {
    sum += get16(p, i);
  }
  if (i < p.size()) {
    sum += std::uint32_t{p[i]} << 8;
  }
  return sum;
}

}

bool set_src_v4(std::span<std::uint8_t> pkt, Ipv4 addr) noexcept { return set_addr(pkt, 12, addr); }

bool set_dst_v4(std::span<std::uint8_t> pkt, Ipv4 addr) noexcept { return set_addr(pkt, 16, addr); }

std::span<std::uint8_t> quoted_v4(std::span<std::uint8_t> pkt) noexcept {
  if (pkt.size() < 20 || (pkt[0] >> 4) != 4 || pkt[9] != proto_icmp || (get16(pkt, 6) & 0x3fffu) != 0) {
    return {};
  }
  const std::size_t at = std::size_t{pkt[0] & 0x0fu} * 4;
  if (at < 20 || pkt.size() < at + 8 + 20) {
    return {};
  }
  // Unreachable, source quench, redirect, time exceeded, parameter problem.
  const auto type = pkt[at];
  if (type != 3 && type != 4 && type != 5 && type != 11 && type != 12) {
    return {};
  }
  const auto quoted = pkt.subspan(at + 8);
  return (quoted[0] >> 4) == 4 ? quoted : std::span<std::uint8_t>{};
}

void renew_icmp_v4(std::span<std::uint8_t> pkt) noexcept {
  const auto icmp = pkt.subspan(std::size_t{pkt[0] & 0x0fu} * 4);
  set16(icmp, 2, 0);
  set16(icmp, 2, static_cast<std::uint16_t>(~fold(sum_bytes(icmp, 0))));
}

std::optional<Ports4> ports_v4(std::span<const std::uint8_t> pkt) noexcept {
  if (pkt.size() < 20 || (pkt[0] >> 4) != 4) {
    return std::nullopt;
  }
  Ports4 out{pkt[9], 0, 0};
  const std::size_t at = std::size_t{pkt[0] & 0x0fu} * 4;
  if ((out.protocol == proto_tcp || out.protocol == proto_udp) && (get16(pkt, 6) & 0x1fffu) == 0 && at >= 20 &&
      pkt.size() >= at + 4) {
    out.src = get16(pkt, at);
    out.dst = get16(pkt, at + 2);
  }
  return out;
}

std::optional<Udp4> udp_v4(std::span<const std::uint8_t> pkt) noexcept {
  auto m = inspect(pkt);
  if (!m || m->version != 4 || m->protocol != proto_udp || m->header_size < 28 || (get16(pkt, 6) & 0x3fffu) != 0) {
    return std::nullopt;
  }
  const std::size_t l4 = m->header_size - 8;
  const std::size_t len = get16(pkt, l4 + 4);
  if (len < 8 || l4 + len > pkt.size()) {
    return std::nullopt;
  }
  Udp4 u;
  u.src = *src_v4(pkt);
  u.dst = *dst_v4(pkt);
  u.src_port = m->src_port;
  u.dst_port = m->dst_port;
  u.payload = pkt.subspan(m->header_size, len - 8);
  return u;
}

namespace {

// An IPv4 header and room for `size` bytes after it.
std::vector<std::uint8_t> ipv4(Ipv4 src, Ipv4 dst, std::uint8_t protocol, std::size_t size) {
  std::vector<std::uint8_t> out(20 + size, 0);
  const std::span<std::uint8_t> p(out);
  p[0] = 0x45;
  set16(p, 2, static_cast<std::uint16_t>(out.size()));
  set16(p, 6, 0x4000);
  p[8] = 64;
  p[9] = protocol;
  set16(p, 12, static_cast<std::uint16_t>(src.value >> 16));
  set16(p, 14, static_cast<std::uint16_t>(src.value));
  set16(p, 16, static_cast<std::uint16_t>(dst.value >> 16));
  set16(p, 18, static_cast<std::uint16_t>(dst.value));
  set16(p, 10, static_cast<std::uint16_t>(~fold(sum_bytes(p.first(20), 0))));
  return out;
}

// The checksum of what follows the header, together with the addresses.
std::uint16_t check_with_addresses(std::span<const std::uint8_t> p) {
  std::uint32_t sum = sum_bytes(p.subspan(12, 8), 0);
  sum += p[9];
  sum += static_cast<std::uint32_t>(p.size() - 20);
  return static_cast<std::uint16_t>(~fold(sum_bytes(p.subspan(20), sum)));
}

}

std::vector<std::uint8_t> build_udp_v4(Ipv4 src, std::uint16_t src_port, Ipv4 dst, std::uint16_t dst_port,
                                       std::span<const std::uint8_t> payload) {
  const std::size_t total = 28 + payload.size();
  if (total > 0xffff) {
    return {};
  }
  auto out = ipv4(src, dst, proto_udp, total - 20);
  const std::span<std::uint8_t> p(out);
  set16(p, 20, src_port);
  set16(p, 22, dst_port);
  set16(p, 24, static_cast<std::uint16_t>(total - 20));
  std::copy(payload.begin(), payload.end(), out.begin() + 28);
  const auto check = check_with_addresses(p);
  set16(p, 26, check == 0 ? 0xffff : check);
  return out;
}

namespace {

constexpr std::uint8_t tcp_fin = 0x01, tcp_syn = 0x02, tcp_rst = 0x04, tcp_ack = 0x10;

// The TCP header that refuses the segment `tcp`, without its checksum.
void write_reset(std::span<std::uint8_t> out, std::span<const std::uint8_t> tcp, std::size_t payload) {
  const std::uint8_t flags = tcp[13];
  set16(out, 0, get16(tcp, 2));
  set16(out, 2, get16(tcp, 0));
  out[12] = 5 << 4;
  if ((flags & tcp_ack) != 0) {
    std::copy_n(tcp.begin() + 8, 4, out.begin() + 4);
    out[13] = tcp_rst;
    return;
  }
  const auto seq = (std::uint32_t{get16(tcp, 4)} << 16) | get16(tcp, 6);
  const auto next = static_cast<std::uint32_t>(seq + payload + ((flags & tcp_syn) != 0 ? 1 : 0) +
                                               ((flags & tcp_fin) != 0 ? 1 : 0));
  set16(out, 8, static_cast<std::uint16_t>(next >> 16));
  set16(out, 10, static_cast<std::uint16_t>(next));
  out[13] = tcp_rst | tcp_ack;
}

}

std::vector<std::uint8_t> refusal_v4(std::span<const std::uint8_t> pkt) {
  const auto m = inspect(pkt);
  // Later fragments have no ports, and a refusal is never refused.
  if (!m || m->version != 4 || (get16(pkt, 6) & 0x1fffu) != 0 || m->src_port == 0) {
    return {};
  }
  const Ipv4 from = *dst_v4(pkt);
  const Ipv4 to = *src_v4(pkt);
  const std::size_t l4 = std::size_t{pkt[0] & 0x0fu} * 4;
  if (m->protocol == proto_tcp) {
    if ((m->tcp_flags & tcp_rst) != 0) {
      return {};
    }
    auto out = ipv4(from, to, proto_tcp, 20);
    const std::span<std::uint8_t> p(out);
    write_reset(p.subspan(20), pkt.subspan(l4), m->payload_size);
    set16(p, 36, check_with_addresses(p));
    return out;
  }
  if (m->protocol != proto_udp) {
    return {};
  }
  const std::size_t quoted = l4 + 8;
  auto out = ipv4(from, to, proto_icmp, 8 + quoted);
  const std::span<std::uint8_t> p(out);
  p[20] = 3;
  p[21] = 3;
  std::copy_n(pkt.begin(), quoted, out.begin() + 28);
  set16(p, 22, static_cast<std::uint16_t>(~fold(sum_bytes(p.subspan(20), 0))));
  return out;
}

std::optional<Payload6> payload_v6(std::span<const std::uint8_t> pkt) noexcept {
  constexpr std::uint8_t hop_by_hop = 0, routing = 43, fragment = 44, options = 60, mobility = 135, hip = 139,
                         shim = 140;
  if (pkt.size() < 40 || (pkt[0] >> 4) != 6) {
    return std::nullopt;
  }
  Payload6 out{pkt[6], 40, false};
  if (out.protocol == fragment) {
    if (pkt.size() < 48) {
      return std::nullopt;
    }
    out = {pkt[40], 48, (get16(pkt, 42) >> 3) != 0};
  }
  for (const auto other : {hop_by_hop, routing, fragment, options, mobility, hip, shim}) {
    if (out.protocol == other) {
      return std::nullopt;
    }
  }
  return out;
}

namespace {

constexpr std::size_t src6 = 8;
constexpr std::size_t dst6 = 24;

std::optional<Ip> addr_v6(std::span<const std::uint8_t> pkt, std::size_t at) noexcept {
  if (pkt.size() < 40 || (pkt[0] >> 4) != 6) {
    return std::nullopt;
  }
  return Ipv6::from_bytes(pkt.subspan(at).first<16>());
}

bool set_addr_v6(std::span<std::uint8_t> pkt, std::size_t at, Ipv6 addr) noexcept {
  const auto payload = payload_v6(pkt);
  if (!payload) {
    return false;
  }
  // The header has no checksum of its own; the one of what it carries covers the addresses.
  std::size_t check = 0;
  if (!payload->later_fragment) {
    check = payload->protocol == proto_tcp     ? payload->at + 16
            : payload->protocol == proto_udp   ? payload->at + 6
            : payload->protocol == proto_icmp6 ? payload->at + 2
                                               : 0;
  }
  if (check + 2 > pkt.size()) {
    return false;
  }
  const auto to = addr.bytes();
  for (std::size_t i = 0; i < to.size(); i += 4) {
    const auto word = [](std::span<const std::uint8_t> p, std::size_t off) {
      return (std::uint32_t{get16(p, off)} << 16) | get16(p, off + 2);
    };
    if (check != 0) {
      set16(pkt, check, adjust(get16(pkt, check), word(pkt, at + i), word(to, i)));
    }
  }
  if (check != 0 && payload->protocol == proto_udp && get16(pkt, check) == 0) {
    set16(pkt, check, 0xffff);
  }
  std::copy(to.begin(), to.end(), pkt.begin() + static_cast<std::ptrdiff_t>(at));
  return true;
}

// An IPv6 header from the receiver of pkt to its sender, and room for `size` bytes after it.
std::vector<std::uint8_t> answer_v6(std::span<const std::uint8_t> pkt, std::uint8_t protocol, std::size_t size) {
  std::vector<std::uint8_t> out(40 + size, 0);
  const std::span<std::uint8_t> p(out);
  p[0] = 0x60;
  set16(p, 4, static_cast<std::uint16_t>(size));
  p[6] = protocol;
  p[7] = 64;
  std::copy_n(pkt.begin() + dst6, 16, out.begin() + src6);
  std::copy_n(pkt.begin() + src6, 16, out.begin() + dst6);
  return out;
}

std::uint16_t check_with_addresses_v6(std::span<const std::uint8_t> p) {
  std::uint32_t sum = sum_bytes(p.subspan(src6, 32), 0);
  sum += p[6];
  sum += static_cast<std::uint32_t>(p.size() - 40);
  return static_cast<std::uint16_t>(~fold(sum_bytes(p.subspan(40), sum)));
}

std::vector<std::uint8_t> refusal_v6(std::span<const std::uint8_t> pkt) {
  const auto payload = payload_v6(pkt);
  if (!payload || payload->at != 40) {
    return {};
  }
  if (payload->protocol == proto_tcp && pkt.size() >= 60) {
    const std::size_t head = std::size_t{static_cast<std::uint8_t>(pkt[52] >> 4)} * 4;
    if (head < 20 || pkt.size() < 40 + head || (pkt[53] & tcp_rst) != 0) {
      return {};
    }
    auto out = answer_v6(pkt, proto_tcp, 20);
    write_reset(std::span(out).subspan(40), pkt.subspan(40), pkt.size() - 40 - head);
    set16(out, 56, check_with_addresses_v6(out));
    return out;
  }
  if (payload->protocol != proto_udp || pkt.size() < 48) {
    return {};
  }
  // ICMPv6 "port unreachable", with as much of the packet as fits into the smallest one everyone takes.
  const std::size_t quoted = std::min<std::size_t>(pkt.size(), 1280 - 48);
  auto out = answer_v6(pkt, proto_icmp6, 8 + quoted);
  out[40] = 1;
  out[41] = 4;
  std::copy_n(pkt.begin(), quoted, out.begin() + 48);
  set16(out, 42, check_with_addresses_v6(out));
  return out;
}

}

std::optional<Ip> src(std::span<const std::uint8_t> pkt) noexcept {
  const auto v4 = src_v4(pkt);
  return v4 ? std::optional<Ip>(*v4) : addr_v6(pkt, src6);
}

std::optional<Ip> dst(std::span<const std::uint8_t> pkt) noexcept {
  const auto v4 = dst_v4(pkt);
  return v4 ? std::optional<Ip>(*v4) : addr_v6(pkt, dst6);
}

bool set_src(std::span<std::uint8_t> pkt, const Ip& addr) noexcept {
  return addr.is_v4() ? set_src_v4(pkt, addr.v4()) : set_addr_v6(pkt, src6, addr.v6());
}

bool set_dst(std::span<std::uint8_t> pkt, const Ip& addr) noexcept {
  return addr.is_v4() ? set_dst_v4(pkt, addr.v4()) : set_addr_v6(pkt, dst6, addr.v6());
}

std::vector<std::uint8_t> refusal(std::span<const std::uint8_t> pkt) {
  return !pkt.empty() && (pkt[0] >> 4) == 6 ? refusal_v6(pkt) : refusal_v4(pkt);
}

}
