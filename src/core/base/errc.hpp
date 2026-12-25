#pragma once

#include <cstdint>
#include <expected>

namespace roommate::core {

enum class Errc : std::uint16_t {
  ok = 0,
  loop_init = 100,
  async_init = 101,
  timer_init = 102,
  poll_init = 103,
  closed = 104,
  truncated = 200,
  malformed = 201,
  too_large = 202,
  unsupported = 203,
  invalid_argument = 300,
  auth_failed = 400,
  expired = 401,
  replayed = 402,
  gave_up = 403,
  rejected = 404,
  io = 500,
  tun_open = 501,
  socket = 502,
  tls = 503,
  quic = 504,
};

template <typename T>
using Result = std::expected<T, Errc>;

using Status = std::expected<void, Errc>;

inline constexpr std::unexpected<Errc> fail(Errc e) noexcept { return std::unexpected<Errc>(e); }

}
