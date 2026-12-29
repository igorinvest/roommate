#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::core::packet {

struct Meta {
  std::uint8_t version = 0;
  std::uint8_t protocol = 0;
  std::size_t size = 0;
  std::size_t header_size = 0;
  std::uint16_t src_port = 0;
  std::uint16_t dst_port = 0;
  std::uint8_t tcp_flags = 0;
  std::size_t payload_size = 0;
  bool payload_starts_tls_handshake = false;
};

inline constexpr std::uint8_t proto_icmp = 1;
inline constexpr std::uint8_t proto_tcp = 6;
inline constexpr std::uint8_t proto_udp = 17;
inline constexpr std::uint8_t proto_icmp6 = 58;

std::optional<Meta> inspect(std::span<const std::uint8_t> pkt) noexcept;

std::optional<Ipv4> src_v4(std::span<const std::uint8_t> pkt) noexcept;
std::optional<Ipv4> dst_v4(std::span<const std::uint8_t> pkt) noexcept;

// The TCP or UDP port the packet goes to. Empty for other protocols and for the later fragments of a
// packet, which carry no port.
std::optional<std::uint16_t> dst_port_v4(std::span<const std::uint8_t> pkt) noexcept;

bool set_src_v4(std::span<std::uint8_t> pkt, Ipv4 addr) noexcept;
bool set_dst_v4(std::span<std::uint8_t> pkt, Ipv4 addr) noexcept;

// The start of the packet that an ICMP error is about; empty when pkt is no such error. After a change in it, the error
// needs renew_icmp_v4.
std::span<std::uint8_t> quoted_v4(std::span<std::uint8_t> pkt) noexcept;
void renew_icmp_v4(std::span<std::uint8_t> pkt) noexcept;

// The kind of packet and its ports; the ports are 0 where it has none, as in the later fragments of a packet.
struct Ports4 {
  std::uint8_t protocol = 0;
  std::uint16_t src = 0;
  std::uint16_t dst = 0;
};
std::optional<Ports4> ports_v4(std::span<const std::uint8_t> pkt) noexcept;

struct Udp4 {
  Ipv4 src;
  Ipv4 dst;
  std::uint16_t src_port = 0;
  std::uint16_t dst_port = 0;
  std::span<const std::uint8_t> payload;
};

std::optional<Udp4> udp_v4(std::span<const std::uint8_t> pkt) noexcept;
std::vector<std::uint8_t> build_udp_v4(Ipv4 src, std::uint16_t src_port, Ipv4 dst, std::uint16_t dst_port,
                                       std::span<const std::uint8_t> payload);

// What an IPv6 packet carries: the protocol, and where its own header starts.
struct Payload6 {
  std::uint8_t protocol = 0;
  std::size_t at = 0;
  bool later_fragment = false;  // no ports in this one
};

// Empty for anything but an IPv6 packet, and for one with extension headers other than "fragment": such
// headers can hide the port from a check, and ordinary programs do not send them.
std::optional<Payload6> payload_v6(std::span<const std::uint8_t> pkt) noexcept;

// The same for both kinds of packets. An address of the other kind than the packet's is not set.
std::optional<Ip> src(std::span<const std::uint8_t> pkt) noexcept;
std::optional<Ip> dst(std::span<const std::uint8_t> pkt) noexcept;
bool set_src(std::span<std::uint8_t> pkt, const Ip& addr) noexcept;
bool set_dst(std::span<std::uint8_t> pkt, const Ip& addr) noexcept;

// The answer that tells a program at once that nothing is at the address it sent pkt to: a TCP reset, or
// for UDP an ICMP "port unreachable". Empty when such a packet gets no answer.
std::vector<std::uint8_t> refusal_v4(std::span<const std::uint8_t> pkt);
std::vector<std::uint8_t> refusal(std::span<const std::uint8_t> pkt);

}
