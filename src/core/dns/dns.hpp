#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::core::dns {

inline constexpr std::uint16_t type_a = 1;
inline constexpr std::uint16_t type_aaaa = 28;
inline constexpr std::uint16_t class_in = 1;

enum class Rcode : std::uint8_t { noerror = 0, formerr = 1, servfail = 2, nxdomain = 3, notimp = 4, refused = 5 };

struct Question {
  std::string name;
  std::uint16_t type = type_a;
  std::uint16_t cls = class_in;
};

struct Query {
  std::uint16_t id = 0;
  bool rd = false;
  Question question;
};

struct Record {
  Ip addr;
  std::uint32_t ttl = 0;
};

struct Answer {
  std::uint16_t id = 0;
  Rcode rcode = Rcode::noerror;
  Question question;
  std::vector<Record> records;
};

std::optional<Query> parse_query(std::span<const std::uint8_t> msg);
// Makes every record of an answer expire after at most `seconds`. Stops where the message is damaged.
void limit_ttl(std::span<std::uint8_t> msg, std::uint32_t seconds);
std::optional<Answer> parse_answer(std::span<const std::uint8_t> msg);

std::vector<std::uint8_t> build_query(std::uint16_t id, const Question& q);
std::vector<std::uint8_t> build_answer(const Query& q, Rcode rcode, std::span<const Record> records);

bool name_in(std::string_view name, std::string_view domain) noexcept;

}
