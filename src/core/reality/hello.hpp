#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace roommate::core::hello {

inline constexpr std::size_t max_hello = 16384;

struct ClientHello {
  std::array<std::uint8_t, 32> random{};
  std::vector<std::uint8_t> session_id;
  std::optional<std::array<std::uint8_t, 32>> x25519;
  std::string sni;
  std::vector<std::string> alpn;
  bool tls13 = false;
};

enum class Status : std::uint8_t { need_more, invalid, ok };

struct Parsed {
  Status status = Status::need_more;
  ClientHello hello;
  std::size_t consumed = 0;
};

Parsed parse(std::span<const std::uint8_t> stream);

}
