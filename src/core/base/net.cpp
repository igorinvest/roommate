#include "core/base/net.hpp"

#include <charconv>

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
  return std::to_string(b[0]) + '.' + std::to_string(b[1]) + '.' + std::to_string(b[2]) + '.' +
         std::to_string(b[3]);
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

}
