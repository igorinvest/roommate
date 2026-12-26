#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::test {

// The sum over what an IPv6 packet carries and its addresses; 0xffff when the checksum inside is right.
inline std::uint16_t sum6(std::span<const std::uint8_t> pkt, std::uint8_t protocol, std::size_t at = 40) {
  std::uint32_t sum = protocol + static_cast<std::uint32_t>(pkt.size() - at);
  const auto add = [&](std::span<const std::uint8_t> part) {
    for (std::size_t i = 0; i < part.size(); ++i) {
      sum += static_cast<std::uint32_t>(part[i]) << (i % 2 == 0 ? 8 : 0);
    }
  };
  add(pkt.subspan(8, 32));
  add(pkt.subspan(at));
  while ((sum >> 16) != 0) {
    sum = (sum & 0xffffu) + (sum >> 16);
  }
  return static_cast<std::uint16_t>(sum);
}

// An IPv6 packet as it is, without any checksum.
inline std::vector<std::uint8_t> packet6(const char* src, const char* dst, std::uint8_t next,
                                         std::span<const std::uint8_t> payload) {
  std::vector<std::uint8_t> out(40, 0);
  out[0] = 0x60;
  out[4] = static_cast<std::uint8_t>(payload.size() >> 8);
  out[5] = static_cast<std::uint8_t>(payload.size());
  out[6] = next;
  out[7] = 64;
  const auto from = core::Ipv6::parse(src)->bytes();
  const auto to = core::Ipv6::parse(dst)->bytes();
  std::copy(from.begin(), from.end(), out.begin() + 8);
  std::copy(to.begin(), to.end(), out.begin() + 24);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

inline void put_check6(std::vector<std::uint8_t>& pkt, std::uint8_t protocol, std::size_t check) {
  pkt[check] = pkt[check + 1] = 0;
  const auto sum = static_cast<std::uint16_t>(~sum6(pkt, protocol));
  pkt[check] = static_cast<std::uint8_t>(sum >> 8);
  pkt[check + 1] = static_cast<std::uint8_t>(sum);
}

// A UDP packet from port 40000 with `size` bytes of data.
inline std::vector<std::uint8_t> udp6(const char* src, const char* dst, std::uint16_t port, std::size_t size = 9) {
  std::vector<std::uint8_t> udp(8 + size, 0x5a);
  udp[0] = 0x9c;
  udp[1] = 0x40;
  udp[2] = static_cast<std::uint8_t>(port >> 8);
  udp[3] = static_cast<std::uint8_t>(port);
  udp[4] = static_cast<std::uint8_t>(udp.size() >> 8);
  udp[5] = static_cast<std::uint8_t>(udp.size());
  auto out = packet6(src, dst, 17, udp);
  put_check6(out, 17, 46);
  return out;
}

// A TCP segment without data from port 40000.
inline std::vector<std::uint8_t> tcp6(const char* src, const char* dst, std::uint16_t port, std::uint8_t flags,
                                      std::uint32_t seq = 0, std::uint32_t ack = 0) {
  std::vector<std::uint8_t> tcp(20, 0);
  tcp[0] = 0x9c;
  tcp[1] = 0x40;
  tcp[2] = static_cast<std::uint8_t>(port >> 8);
  tcp[3] = static_cast<std::uint8_t>(port);
  for (unsigned i = 0; i < 4; ++i) {
    tcp[4 + i] = static_cast<std::uint8_t>(seq >> (24 - 8 * i));
    tcp[8 + i] = static_cast<std::uint8_t>(ack >> (24 - 8 * i));
  }
  tcp[12] = 0x50;
  tcp[13] = flags;
  tcp[14] = 0xff;
  tcp[15] = 0xff;
  auto out = packet6(src, dst, 6, tcp);
  put_check6(out, 6, 56);
  return out;
}

}
