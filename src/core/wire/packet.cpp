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

std::vector<std::uint8_t> refusal_v4(std::span<const std::uint8_t> pkt) {
  constexpr std::uint8_t fin = 0x01, syn = 0x02, rst = 0x04, ack = 0x10;
  const auto m = inspect(pkt);
  // Later fragments have no ports, and a refusal is never refused.
  if (!m || m->version != 4 || (get16(pkt, 6) & 0x1fffu) != 0 || m->src_port == 0) {
    return {};
  }
  const Ipv4 from = *dst_v4(pkt);
  const Ipv4 to = *src_v4(pkt);
  const std::size_t l4 = std::size_t{pkt[0] & 0x0fu} * 4;
  if (m->protocol == proto_tcp) {
    if ((m->tcp_flags & rst) != 0) {
      return {};
    }
    auto out = ipv4(from, to, proto_tcp, 20);
    const std::span<std::uint8_t> p(out);
    set16(p, 20, m->dst_port);
    set16(p, 22, m->src_port);
    p[32] = 5 << 4;
    if ((m->tcp_flags & ack) != 0) {
      std::copy_n(pkt.begin() + static_cast<std::ptrdiff_t>(l4) + 8, 4, out.begin() + 24);
      p[33] = rst;
    } else {
      const auto seq = (std::uint32_t{get16(pkt, l4 + 4)} << 16) | get16(pkt, l4 + 6);
      const auto next = static_cast<std::uint32_t>(seq + m->payload_size + ((m->tcp_flags & syn) != 0 ? 1 : 0) +
                                                   ((m->tcp_flags & fin) != 0 ? 1 : 0));
      set16(p, 28, static_cast<std::uint16_t>(next >> 16));
      set16(p, 30, static_cast<std::uint16_t>(next));
      p[33] = rst | ack;
    }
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

}
