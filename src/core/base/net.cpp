#include "core/base/net.hpp"

#include <algorithm>
#include <charconv>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

namespace roommate::core {

namespace {

template <typename T>
bool parse_num(std::string_view s, T& out, T max) noexcept {
  if (s.empty() || s.size() > 5) {
    return false;
  }
  unsigned v = 0;
  auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (ec != std::errc{} || p != s.data() + s.size() || v > max) {
    return false;
  }
  if (s.size() > 1 && s[0] == '0') {
    return false;
  }
  out = static_cast<T>(v);
  return true;
}

}

std::optional<Ipv4> Ipv4::parse(std::string_view s) noexcept {
  std::uint32_t v = 0;
  for (int i = 0; i < 4; ++i) {
    auto dot = s.find('.');
    if ((i < 3) != (dot != std::string_view::npos)) {
      return std::nullopt;
    }
    std::uint8_t octet = 0;
    if (!parse_num<std::uint8_t>(s.substr(0, dot), octet, 255)) {
      return std::nullopt;
    }
    v = (v << 8) | octet;
    s = i < 3 ? s.substr(dot + 1) : std::string_view{};
  }
  return Ipv4{v};
}

std::array<std::uint8_t, 4> Ipv4::bytes() const noexcept {
  return {static_cast<std::uint8_t>(value >> 24), static_cast<std::uint8_t>(value >> 16),
          static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
}

std::string Ipv4::str() const {
  auto b = bytes();
  return std::to_string(b[0]) + '.' + std::to_string(b[1]) + '.' + std::to_string(b[2]) + '.' + std::to_string(b[3]);
}

std::optional<Ipv4Prefix> Ipv4Prefix::parse(std::string_view s) noexcept {
  auto slash = s.find('/');
  if (slash == std::string_view::npos) {
    return std::nullopt;
  }
  auto a = Ipv4::parse(s.substr(0, slash));
  std::uint8_t len = 0;
  if (!a || !parse_num<std::uint8_t>(s.substr(slash + 1), len, 32)) {
    return std::nullopt;
  }
  return Ipv4Prefix{*a, len};
}

std::string Ipv4Prefix::str() const { return addr.str() + '/' + std::to_string(len); }

std::optional<Endpoint> Endpoint::parse(std::string_view s) noexcept {
  auto colon = s.rfind(':');
  if (colon == std::string_view::npos) {
    return std::nullopt;
  }
  auto a = Ipv4::parse(s.substr(0, colon));
  std::uint16_t port = 0;
  if (!a || !parse_num<std::uint16_t>(s.substr(colon + 1), port, 65535)) {
    return std::nullopt;
  }
  return Endpoint{*a, port};
}

std::string Endpoint::str() const { return addr.str() + ':' + std::to_string(port); }

std::optional<Ipv6> Ipv6::parse(std::string_view s) noexcept {
  std::array<char, INET6_ADDRSTRLEN> text{};
  std::array<std::uint8_t, 16> b{};
  // macOS would take an interface name after a "%".
  if (s.size() >= text.size() || s.find_first_of(std::string_view("\0%", 2)) != std::string_view::npos) {
    return std::nullopt;
  }
  std::copy(s.begin(), s.end(), text.begin());
  if (::inet_pton(AF_INET6, text.data(), b.data()) != 1) {
    return std::nullopt;
  }
  return from_bytes(b);
}

Ipv6 Ipv6::from_bytes(std::span<const std::uint8_t, 16> b) noexcept {
  uint128 v = 0;
  for (const auto x : b) {
    v = (v << 8) | x;
  }
  return Ipv6{v};
}

std::array<std::uint8_t, 16> Ipv6::bytes() const noexcept {
  std::array<std::uint8_t, 16> out{};
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<std::uint8_t>(value >> (120 - 8 * i));
  }
  return out;
}

std::string Ipv6::str() const {
  std::array<char, INET6_ADDRSTRLEN> text{};
  const auto b = bytes();
  const char* s = ::inet_ntop(AF_INET6, b.data(), text.data(), text.size());
  return s != nullptr ? s : "";
}

std::optional<Ipv6Prefix> Ipv6Prefix::parse(std::string_view s) noexcept {
  const auto slash = s.find('/');
  if (slash == std::string_view::npos) {
    return std::nullopt;
  }
  const auto a = Ipv6::parse(s.substr(0, slash));
  std::uint8_t len = 0;
  if (!a || !parse_num<std::uint8_t>(s.substr(slash + 1), len, 128)) {
    return std::nullopt;
  }
  return Ipv6Prefix{*a, len};
}

std::string Ipv6Prefix::str() const { return addr.str() + '/' + std::to_string(len); }

namespace {

constexpr Ipv6Prefix mapped_v4{Ipv6{uint128{0xffff} << 32}, 96};

}

std::optional<Ip> Ip::parse(std::string_view s) noexcept {
  if (const auto a = Ipv4::parse(s)) {
    return *a;
  }
  const auto a = Ipv6::parse(s);
  if (!a) {
    return std::nullopt;
  }
  return mapped_v4.contains(*a) ? Ip(Ipv4{static_cast<std::uint32_t>(a->value)}) : Ip(*a);
}

std::optional<Prefix> Prefix::parse(std::string_view s) noexcept {
  if (const auto p = Ipv4Prefix::parse(s)) {
    return *p;
  }
  const auto p = Ipv6Prefix::parse(s);
  if (!p || mapped_v4.contains(p->addr)) {
    return std::nullopt;
  }
  return *p;
}

std::optional<Destination> Destination::parse(std::string_view s) noexcept {
  if (!s.starts_with('[')) {
    const auto e = Endpoint::parse(s);
    return e ? std::optional<Destination>(*e) : std::nullopt;
  }
  const auto end = s.find("]:");
  std::uint16_t port = 0;
  if (end == std::string_view::npos || !parse_num<std::uint16_t>(s.substr(end + 2), port, 65535)) {
    return std::nullopt;
  }
  const auto inside = s.substr(1, end - 1);
  // Only IPv6 is written in brackets.
  const auto a = inside.find(':') != std::string_view::npos ? Ip::parse(inside) : std::nullopt;
  return a ? std::optional<Destination>(Destination{*a, port}) : std::nullopt;
}

}
