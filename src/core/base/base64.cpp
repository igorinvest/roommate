#include "core/base/base64.hpp"

#include <array>

namespace roommate::core::base64 {

namespace {

constexpr std::string_view std_alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::string_view url_alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

constexpr std::array<std::int8_t, 256> make_table() {
  std::array<std::int8_t, 256> t{};
  for (auto& v : t) {
    v = -1;
  }
  for (std::size_t i = 0; i < 64; ++i) {
    t[static_cast<std::uint8_t>(std_alphabet[i])] = static_cast<std::int8_t>(i);
    t[static_cast<std::uint8_t>(url_alphabet[i])] = static_cast<std::int8_t>(i);
  }
  return t;
}

constexpr auto table = make_table();

}

std::string encode(std::span<const std::uint8_t> in, bool url) {
  const auto alpha = url ? url_alphabet : std_alphabet;
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  std::size_t i = 0;
  for (; i + 3 <= in.size(); i += 3) {
    const std::uint32_t v = (std::uint32_t{in[i]} << 16) | (std::uint32_t{in[i + 1]} << 8) | in[i + 2];
    out += alpha[(v >> 18) & 63];
    out += alpha[(v >> 12) & 63];
    out += alpha[(v >> 6) & 63];
    out += alpha[v & 63];
  }
  const std::size_t rest = in.size() - i;
  if (rest > 0) {
    std::uint32_t v = std::uint32_t{in[i]} << 16;
    if (rest == 2) {
      v |= std::uint32_t{in[i + 1]} << 8;
    }
    out += alpha[(v >> 18) & 63];
    out += alpha[(v >> 12) & 63];
    if (rest == 2) {
      out += alpha[(v >> 6) & 63];
    }
    if (!url) {
      out.append(rest == 1 ? 2 : 1, '=');
    }
  }
  return out;
}

Result<std::vector<std::uint8_t>> decode(std::string_view in) {
  while (!in.empty() && in.back() == '=') {
    in.remove_suffix(1);
  }
  if (in.size() % 4 == 1) {
    return fail(Errc::malformed);
  }
  std::vector<std::uint8_t> out;
  out.reserve(in.size() * 3 / 4);
  std::uint32_t acc = 0;
  int bits = 0;
  for (char c : in) {
    const auto v = table[static_cast<std::uint8_t>(c)];
    if (v < 0) {
      return fail(Errc::malformed);
    }
    acc = (acc << 6) | static_cast<std::uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xffu));
    }
  }
  if (bits > 0 && (acc & ((1u << bits) - 1)) != 0) {
    return fail(Errc::malformed);
  }
  return out;
}

}
