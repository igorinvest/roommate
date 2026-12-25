#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "core/base/varint.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  namespace varint = roommate::core::varint;
  auto d = varint::decode(std::span(data, size));
  if (!d) {
    return 0;
  }
  std::array<std::uint8_t, 8> buf{};
  auto n = varint::encode(d->value, buf);
  if (!n || *n > d->size) {
    std::abort();
  }
  auto again = varint::decode(std::span(buf).first(*n));
  if (!again || again->value != d->value) {
    std::abort();
  }
  return 0;
}
