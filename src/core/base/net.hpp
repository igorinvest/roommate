#pragma once

#include <array>
#include <cstdint>
#include <optional>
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

}
