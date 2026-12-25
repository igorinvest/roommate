#include "core/base/varint.hpp"

namespace roommate::core::varint {

Result<Decoded> decode(std::span<const std::uint8_t> in) noexcept {
  if (in.empty()) {
    return fail(Errc::truncated);
  }
  const std::size_t len = std::size_t{1} << (in[0] >> 6);
  if (in.size() < len) {
    return fail(Errc::truncated);
  }
  std::uint64_t v = in[0] & 0x3fu;
  for (std::size_t i = 1; i < len; ++i) {
    v = (v << 8) | in[i];
  }
  return Decoded{v, len};
}

Result<std::size_t> encode(std::uint64_t v, std::span<std::uint8_t> out) noexcept {
  if (v > max_value) {
    return fail(Errc::too_large);
  }
  const std::size_t len = size_of(v);
  if (out.size() < len) {
    return fail(Errc::truncated);
  }
  const std::uint8_t prefix = len == 1 ? 0x00 : len == 2 ? 0x40 : len == 4 ? 0x80 : 0xc0;
  for (std::size_t i = len; i-- > 0;) {
    out[i] = static_cast<std::uint8_t>(v & 0xffu);
    v >>= 8;
  }
  out[0] = static_cast<std::uint8_t>(out[0] | prefix);
  return len;
}

}
