#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "core/base/errc.hpp"

namespace roommate::core::varint {

inline constexpr std::uint64_t max_value = (std::uint64_t{1} << 62) - 1;

struct Decoded {
  std::uint64_t value;
  std::size_t size;
};

constexpr std::size_t size_of(std::uint64_t v) noexcept {
  if (v < (1u << 6)) {
    return 1;
  }
  if (v < (1u << 14)) {
    return 2;
  }
  if (v < (std::uint64_t{1} << 30)) {
    return 4;
  }
  return 8;
}

Result<Decoded> decode(std::span<const std::uint8_t> in) noexcept;

Result<std::size_t> encode(std::uint64_t v, std::span<std::uint8_t> out) noexcept;

}
