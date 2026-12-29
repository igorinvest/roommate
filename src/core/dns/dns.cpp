#include "core/dns/dns.hpp"

namespace roommate::core::dns {

namespace {

constexpr std::size_t header_size = 12;
constexpr std::size_t max_name = 255;

std::uint16_t be16(std::span<const std::uint8_t> p, std::size_t off) {
  return static_cast<std::uint16_t>((p[off] << 8) | p[off + 1]);
}

std::uint32_t be32(std::span<const std::uint8_t> p, std::size_t off) {
  return (std::uint32_t{p[off]} << 24) | (std::uint32_t{p[off + 1]} << 16) | (std::uint32_t{p[off + 2]} << 8) |
         p[off + 3];
}

void put16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v >> 8));
  out.push_back(static_cast<std::uint8_t>(v));
}

void put32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  put16(out, static_cast<std::uint16_t>(v >> 16));
  put16(out, static_cast<std::uint16_t>(v));
}

std::optional<std::size_t> read_name(std::span<const std::uint8_t> msg, std::size_t off, std::string* out) {
  std::size_t end = 0;
  std::size_t total = 0;
  int jumps = 0;
  for (;;) {
    if (off >= msg.size()) {
      return std::nullopt;
    }
    const std::uint8_t len = msg[off];
    if ((len & 0xc0u) == 0xc0u) {
      if (off + 1 >= msg.size() || ++jumps > 32) {
        return std::nullopt;
      }
      if (end == 0) {
        end = off + 2;
      }
      off = static_cast<std::size_t>(((len & 0x3fu) << 8) | msg[off + 1]);
      continue;
    }
    if ((len & 0xc0u) != 0) {
      return std::nullopt;
    }
    if (len == 0) {
      return end == 0 ? off + 1 : end;
    }
    if (off + 1 + len > msg.size()) {
      return std::nullopt;
    }
    total += std::size_t{len} + 1;
    if (total > max_name) {
      return std::nullopt;
    }
    if (out != nullptr) {
      if (!out->empty()) {
        out->push_back('.');
      }
      for (std::size_t i = 0; i < len; ++i) {
        char c = static_cast<char>(msg[off + 1 + i]);
        if (c == '.') {
          return std::nullopt;
        }
        if (c >= 'A' && c <= 'Z') {
          c = static_cast<char>(c - 'A' + 'a');
        }
        out->push_back(c);
      }
    }
    off += std::size_t{len} + 1;
  }
}

bool put_name(std::vector<std::uint8_t>& out, std::string_view name) {
  if (name.size() > max_name - 2) {
    return false;
  }
  while (!name.empty()) {
    const auto dot = name.find('.');
    const auto label = name.substr(0, dot);
    if (label.empty() || label.size() > 63) {
      return false;
    }
    out.push_back(static_cast<std::uint8_t>(label.size()));
    out.insert(out.end(), label.begin(), label.end());
    name = dot == std::string_view::npos ? std::string_view{} : name.substr(dot + 1);
  }
  out.push_back(0);
  return true;
}

std::optional<std::size_t> read_question(std::span<const std::uint8_t> msg, std::size_t off, Question& q) {
  auto end = read_name(msg, off, &q.name);
  if (!end || *end + 4 > msg.size()) {
    return std::nullopt;
  }
  q.type = be16(msg, *end);
  q.cls = be16(msg, *end + 2);
  return *end + 4;
}

}

std::optional<Query> parse_query(std::span<const std::uint8_t> msg) {
  if (msg.size() < header_size) {
    return std::nullopt;
  }
  const auto flags = be16(msg, 2);
  if ((flags & 0x8000u) != 0 || ((flags >> 11) & 0xfu) != 0 || be16(msg, 4) != 1 || be16(msg, 6) != 0 ||
      be16(msg, 8) != 0) {
    return std::nullopt;
  }
  Query q;
  q.id = be16(msg, 0);
  q.rd = (flags & 0x0100u) != 0;
  if (!read_question(msg, header_size, q.question)) {
    return std::nullopt;
  }
  return q;
}

std::optional<Answer> parse_answer(std::span<const std::uint8_t> msg) {
  if (msg.size() < header_size) {
    return std::nullopt;
  }
  const auto flags = be16(msg, 2);
  if ((flags & 0x8000u) == 0 || be16(msg, 4) != 1) {
    return std::nullopt;
  }
  Answer a;
  a.id = be16(msg, 0);
  a.rcode = static_cast<Rcode>(flags & 0xfu);
  auto off = read_question(msg, header_size, a.question);
  if (!off) {
    return std::nullopt;
  }
  std::size_t pos = *off;
  const auto count = be16(msg, 6);
  for (std::uint16_t i = 0; i < count; ++i) {
    auto end = read_name(msg, pos, nullptr);
    if (!end || *end + 10 > msg.size()) {
      return std::nullopt;
    }
    const auto type = be16(msg, *end);
    const auto cls = be16(msg, *end + 2);
    const auto ttl = be32(msg, *end + 4);
    const auto rdlen = be16(msg, *end + 8);
    pos = *end + 10;
    if (pos + rdlen > msg.size()) {
      return std::nullopt;
    }
    if (type == a.question.type && cls == class_in) {
      if (type == type_a && rdlen == 4) {
        a.records.push_back({Ipv4{be32(msg, pos)}, ttl});
      } else if (type == type_aaaa && rdlen == 16) {
        a.records.push_back({Ipv6::from_bytes(msg.subspan(pos).first<16>()), ttl});
      }
    }
    pos += rdlen;
  }
  return a;
}

void limit_ttl(std::span<std::uint8_t> msg, std::uint32_t seconds) {
  constexpr std::uint16_t type_opt = 41;  // its "TTL" holds flags
  if (msg.size() < header_size || be16(msg, 4) != 1) {
    return;
  }
  Question q;
  const auto after = read_question(msg, header_size, q);
  if (!after) {
    return;
  }
  std::size_t pos = *after;
  const auto count = std::size_t{be16(msg, 6)} + be16(msg, 8) + be16(msg, 10);
  for (std::size_t i = 0; i < count; ++i) {
    const auto end = read_name(msg, pos, nullptr);
    if (!end || *end + 10 > msg.size()) {
      return;
    }
    if (be16(msg, *end) != type_opt && be32(msg, *end + 4) > seconds) {
      for (std::size_t b = 0; b < 4; ++b) {
        msg[*end + 4 + b] = static_cast<std::uint8_t>(seconds >> (24 - 8 * b));
      }
    }
    pos = *end + 10 + be16(msg, *end + 8);
  }
}

std::vector<std::uint8_t> build_query(std::uint16_t id, const Question& q) {
  std::vector<std::uint8_t> out;
  out.reserve(header_size + q.name.size() + 6);
  put16(out, id);
  put16(out, 0x0100);
  put16(out, 1);
  put16(out, 0);
  put16(out, 0);
  put16(out, 0);
  if (!put_name(out, q.name)) {
    return {};
  }
  put16(out, q.type);
  put16(out, q.cls);
  return out;
}

std::vector<std::uint8_t> build_answer(const Query& q, Rcode rcode, std::span<const Record> records) {
  std::vector<std::uint8_t> out;
  out.reserve(header_size + q.question.name.size() + 6 + records.size() * 28);
  put16(out, q.id);
  put16(out, static_cast<std::uint16_t>(0x8080u | (q.rd ? 0x0100u : 0u) | static_cast<std::uint16_t>(rcode)));
  put16(out, 1);
  put16(out, static_cast<std::uint16_t>(records.size()));
  put16(out, 0);
  put16(out, 0);
  if (!put_name(out, q.question.name)) {
    return {};
  }
  put16(out, q.question.type);
  put16(out, q.question.cls);
  for (const auto& r : records) {
    put16(out, 0xc00c);
    put16(out, r.addr.is_v4() ? type_a : type_aaaa);
    put16(out, class_in);
    put32(out, r.ttl);
    if (r.addr.is_v4()) {
      put16(out, 4);
      put32(out, r.addr.v4().value);
    } else {
      const auto b = r.addr.v6().bytes();
      put16(out, static_cast<std::uint16_t>(b.size()));
      out.insert(out.end(), b.begin(), b.end());
    }
  }
  return out;
}

bool name_in(std::string_view name, std::string_view domain) noexcept {
  if (domain.empty() || name.size() < domain.size()) {
    return false;
  }
  if (name.size() == domain.size()) {
    return name == domain;
  }
  return name.ends_with(domain) && name[name.size() - domain.size() - 1] == '.';
}

}
