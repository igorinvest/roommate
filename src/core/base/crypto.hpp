#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

namespace roommate::core::crypto {

using Digest = std::array<std::uint8_t, 32>;

Digest hmac_sha256(std::span<const std::uint8_t> key, std::initializer_list<std::span<const std::uint8_t>> parts);

Digest sha256(std::span<const std::uint8_t> data);
void random_bytes(std::span<std::uint8_t> out);

template <std::size_t N>
std::array<std::uint8_t, N> random_array() {
  std::array<std::uint8_t, N> a{};
  random_bytes(a);
  return a;
}

std::uint64_t random_u64();

bool equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept;

std::span<const std::uint8_t> bytes(std::string_view s) noexcept;

}
