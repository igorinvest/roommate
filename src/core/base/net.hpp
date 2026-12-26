#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace roommate::core {

struct Ipv4 {
  std::uint32_t value = 0;

  static std::optional<Ipv4> parse(std::string_view s) noexcept;
  std::array<std::uint8_t, 4> bytes() const noexcept;
  std::string str() const;
  friend constexpr bool operator==(Ipv4, Ipv4) = default;
  friend constexpr auto operator<=>(Ipv4, Ipv4) = default;
};

struct Ipv4Prefix {
  Ipv4 addr;
  std::uint8_t len = 0;

  static std::optional<Ipv4Prefix> parse(std::string_view s) noexcept;
  std::uint32_t mask() const noexcept { return len == 0 ? 0u : ~std::uint32_t{0} << (32 - len); }
  Ipv4 network() const noexcept { return Ipv4{addr.value & mask()}; }
  Ipv4 last() const noexcept { return Ipv4{network().value | ~mask()}; }
  bool contains(Ipv4 a) const noexcept { return (a.value & mask()) == network().value; }
  std::uint64_t size() const noexcept { return std::uint64_t{1} << (32 - len); }
  std::string str() const;
  friend constexpr bool operator==(Ipv4Prefix, Ipv4Prefix) = default;
};

struct Endpoint {
  Ipv4 addr;
  std::uint16_t port = 0;

  static std::optional<Endpoint> parse(std::string_view s) noexcept;
  std::string str() const;
  bool operator==(const Endpoint&) const = default;
};

__extension__ using uint128 = unsigned __int128;

struct Ipv6 {
  uint128 value = 0;

  static std::optional<Ipv6> parse(std::string_view s) noexcept;
  static Ipv6 from_bytes(std::span<const std::uint8_t, 16> b) noexcept;
  std::array<std::uint8_t, 16> bytes() const noexcept;
  std::string str() const;
  friend constexpr bool operator==(Ipv6, Ipv6) = default;
  friend constexpr auto operator<=>(Ipv6, Ipv6) = default;
};

struct Ipv6Prefix {
  Ipv6 addr;
  std::uint8_t len = 0;

  static std::optional<Ipv6Prefix> parse(std::string_view s) noexcept;
  constexpr uint128 mask() const noexcept { return len == 0 ? uint128{0} : ~uint128{0} << (128 - len); }
  constexpr Ipv6 network() const noexcept { return Ipv6{addr.value & mask()}; }
  constexpr Ipv6 last() const noexcept { return Ipv6{network().value | ~mask()}; }
  constexpr bool contains(Ipv6 a) const noexcept { return (a.value & mask()) == network().value; }
  std::string str() const;
  friend constexpr bool operator==(Ipv6Prefix, Ipv6Prefix) = default;
};

// An address of either kind. An IPv4 address is never kept in its IPv6 spelling (::ffff:a.b.c.d): one host must
// not have two spellings that pass different checks.
struct Ip {
  std::uint8_t version = 4;
  uint128 value = 0;

  constexpr Ip() = default;
  constexpr Ip(Ipv4 a) noexcept : version(4), value(a.value) {}
  constexpr Ip(Ipv6 a) noexcept : version(6), value(a.value) {}

  static std::optional<Ip> parse(std::string_view s) noexcept;
  constexpr bool is_v4() const noexcept { return version == 4; }
  constexpr bool is_v6() const noexcept { return version == 6; }
  // Only for an address of that kind.
  constexpr Ipv4 v4() const noexcept { return Ipv4{static_cast<std::uint32_t>(value)}; }
  constexpr Ipv6 v6() const noexcept { return Ipv6{value}; }
  std::string str() const { return is_v4() ? v4().str() : v6().str(); }
  friend constexpr bool operator==(const Ip&, const Ip&) = default;
  friend constexpr auto operator<=>(const Ip&, const Ip&) = default;
};

struct Prefix {
  Ip addr;
  std::uint8_t len = 0;

  constexpr Prefix() = default;
  constexpr Prefix(Ip a, std::uint8_t l) noexcept : addr(a), len(l) {}
  // One address.
  constexpr explicit Prefix(Ip a) noexcept : addr(a), len(a.is_v4() ? 32 : 128) {}
  constexpr Prefix(Ipv4Prefix p) noexcept : addr(p.addr), len(p.len) {}
  constexpr Prefix(Ipv6Prefix p) noexcept : addr(p.addr), len(p.len) {}

  static std::optional<Prefix> parse(std::string_view s) noexcept;
  constexpr bool is_v4() const noexcept { return addr.is_v4(); }
  constexpr Ipv4Prefix v4() const noexcept { return {addr.v4(), len}; }
  constexpr Ipv6Prefix v6() const noexcept { return {addr.v6(), len}; }
  Ip network() const noexcept { return is_v4() ? Ip(v4().network()) : Ip(v6().network()); }
  Ip last() const noexcept { return is_v4() ? Ip(v4().last()) : Ip(v6().last()); }
  std::string str() const { return addr.str() + '/' + std::to_string(len); }
  friend constexpr bool operator==(const Prefix&, const Prefix&) = default;
};

// Where a client wants to go.
struct Destination {
  Ip addr;
  std::uint16_t port = 0;

  constexpr Destination() = default;
  constexpr Destination(Ip a, std::uint16_t p) noexcept : addr(a), port(p) {}
  constexpr Destination(const Endpoint& e) noexcept : addr(e.addr), port(e.port) {}

  // "a.b.c.d:port" or "[address]:port".
  static std::optional<Destination> parse(std::string_view s) noexcept;
  std::string str() const { return (addr.is_v4() ? addr.str() : '[' + addr.str() + ']') + ':' + std::to_string(port); }
  bool operator==(const Destination&) const = default;
};

}
