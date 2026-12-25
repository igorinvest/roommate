#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "core/base/varint.hpp"

namespace varint = roommate::core::varint;
using roommate::core::Errc;

TEST(Varint, Rfc9000Examples) {
  struct Case {
    std::vector<std::uint8_t> bytes;
    std::uint64_t value;
  };
  const std::vector<Case> cases = {
      {{0xc2, 0x19, 0x7c, 0x5e, 0xff, 0x14, 0xe8, 0x8c}, 151288809941952652ull},
      {{0x9d, 0x7f, 0x3e, 0x7d}, 494878333ull},
      {{0x7b, 0xbd}, 15293ull},
      {{0x25}, 37ull},
      {{0x40, 0x25}, 37ull},
  };
  for (const auto& c : cases) {
    auto d = varint::decode(c.bytes);
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(d->value, c.value);
    EXPECT_EQ(d->size, c.bytes.size());
  }
}

TEST(Varint, RoundTripAtBoundaries) {
  const std::array<std::uint64_t, 9> values = {0, 63, 64, 16383, 16384, (1ull << 30) - 1, 1ull << 30,
                                               varint::max_value - 1, varint::max_value};
  for (auto v : values) {
    std::array<std::uint8_t, 8> buf{};
    auto n = varint::encode(v, buf);
    ASSERT_TRUE(n.has_value());
    EXPECT_EQ(*n, varint::size_of(v));
    auto d = varint::decode(std::span(buf).first(*n));
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(d->value, v);
  }
}

TEST(Varint, Errors) {
  std::array<std::uint8_t, 8> buf{};
  EXPECT_EQ(varint::encode(varint::max_value + 1, buf).error(), Errc::too_large);
  EXPECT_EQ(varint::encode(16384, std::span(buf).first(2)).error(), Errc::truncated);
  const std::array<std::uint8_t, 3> partial = {0x80, 0x01, 0x02};
  EXPECT_EQ(varint::decode(partial).error(), Errc::truncated);
  EXPECT_EQ(varint::decode({}).error(), Errc::truncated);
}
