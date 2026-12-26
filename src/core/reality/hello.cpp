#include "core/reality/hello.hpp"

#include <algorithm>

namespace roommate::core::hello {

namespace {

constexpr std::uint8_t record_handshake = 22;
constexpr std::uint8_t type_client_hello = 1;
constexpr std::uint16_t ext_server_name = 0;
constexpr std::uint16_t ext_alpn = 16;
constexpr std::uint16_t ext_supported_versions = 43;
constexpr std::uint16_t ext_key_share = 51;
constexpr std::uint16_t group_x25519 = 29;
constexpr std::uint16_t version_tls13 = 0x0304;
constexpr std::size_t max_record = 16384;

class Reader {
public:
  explicit Reader(std::span<const std::uint8_t> d) : d_(d) {}

  bool u8(std::uint8_t& v) {
    if (d_.size() < 1) {
      return false;
    }
    v = d_[0];
    d_ = d_.subspan(1);
    return true;
  }
  bool u16(std::uint16_t& v) {
    if (d_.size() < 2) {
      return false;
    }
    v = static_cast<std::uint16_t>((d_[0] << 8) | d_[1]);
    d_ = d_.subspan(2);
    return true;
  }
  bool u24(std::uint32_t& v) {
    if (d_.size() < 3) {
      return false;
    }
    v = (std::uint32_t{d_[0]} << 16) | (std::uint32_t{d_[1]} << 8) | d_[2];
    d_ = d_.subspan(3);
    return true;
  }
  bool take(std::size_t n, std::span<const std::uint8_t>& out) {
    if (d_.size() < n) {
      return false;
    }
    out = d_.first(n);
    d_ = d_.subspan(n);
    return true;
  }
  bool vec8(std::span<const std::uint8_t>& out) {
    std::uint8_t n = 0;
    return u8(n) && take(n, out);
  }
  bool vec16(std::span<const std::uint8_t>& out) {
    std::uint16_t n = 0;
    return u16(n) && take(n, out);
  }
  bool empty() const noexcept { return d_.empty(); }

private:
  std::span<const std::uint8_t> d_;
};

bool parse_sni(std::span<const std::uint8_t> body, std::string& out) {
  Reader r(body);
  std::span<const std::uint8_t> list;
  if (!r.vec16(list) || !r.empty()) {
    return false;
  }
  Reader l(list);
  while (!l.empty()) {
    std::uint8_t type = 0;
    std::span<const std::uint8_t> name;
    if (!l.u8(type) || !l.vec16(name)) {
      return false;
    }
    if (type == 0 && out.empty()) {
      if (name.empty() || name.size() > 255) {
        return false;
      }
      for (auto c : name) {
        if (c <= 0x20 || c >= 0x7f) {
          return false;
        }
      }
      out.assign(name.begin(), name.end());
      std::transform(out.begin(), out.end(), out.begin(),
                     [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    }
  }
  return true;
}

bool parse_alpn(std::span<const std::uint8_t> body, std::vector<std::string>& out) {
  Reader r(body);
  std::span<const std::uint8_t> list;
  if (!r.vec16(list) || !r.empty()) {
    return false;
  }
  Reader l(list);
  while (!l.empty()) {
    std::span<const std::uint8_t> name;
    if (!l.vec8(name) || name.empty()) {
      return false;
    }
    out.emplace_back(name.begin(), name.end());
  }
  return true;
}

bool parse_versions(std::span<const std::uint8_t> body, bool& tls13) {
  Reader r(body);
  std::span<const std::uint8_t> list;
  if (!r.vec8(list) || !r.empty() || list.size() % 2 != 0) {
    return false;
  }
  for (std::size_t i = 0; i + 1 < list.size(); i += 2) {
    if (((list[i] << 8) | list[i + 1]) == version_tls13) {
      tls13 = true;
    }
  }
  return true;
}

bool parse_key_share(std::span<const std::uint8_t> body, std::optional<std::array<std::uint8_t, 32>>& out) {
  Reader r(body);
  std::span<const std::uint8_t> list;
  if (!r.vec16(list) || !r.empty()) {
    return false;
  }
  Reader l(list);
  while (!l.empty()) {
    std::uint16_t group = 0;
    std::span<const std::uint8_t> key;
    if (!l.u16(group) || !l.vec16(key)) {
      return false;
    }
    if (group == group_x25519) {
      if (key.size() != 32 || out) {
        return false;
      }
      std::array<std::uint8_t, 32> k{};
      std::copy(key.begin(), key.end(), k.begin());
      out = k;
    }
  }
  return true;
}

bool parse_body(std::span<const std::uint8_t> body, ClientHello& h) {
  Reader r(body);
  std::uint16_t legacy = 0;
  std::span<const std::uint8_t> random, sid, suites, comp, exts;
  if (!r.u16(legacy) || !r.take(32, random) || !r.vec8(sid) || sid.size() > 32 || !r.vec16(suites) || suites.empty() ||
      suites.size() % 2 != 0 || !r.vec8(comp) || comp.empty()) {
    return false;
  }
  std::copy(random.begin(), random.end(), h.random.begin());
  h.session_id.assign(sid.begin(), sid.end());
  if (r.empty()) {
    return true;
  }
  if (!r.vec16(exts) || !r.empty()) {
    return false;
  }
  Reader e(exts);
  std::vector<std::uint16_t> seen;
  while (!e.empty()) {
    std::uint16_t type = 0;
    std::span<const std::uint8_t> ext;
    if (!e.u16(type) || !e.vec16(ext)) {
      return false;
    }
    if (std::find(seen.begin(), seen.end(), type) != seen.end()) {
      return false;
    }
    seen.push_back(type);
    bool ok = true;
    if (type == ext_server_name) {
      ok = parse_sni(ext, h.sni);
    } else if (type == ext_alpn) {
      ok = parse_alpn(ext, h.alpn);
    } else if (type == ext_supported_versions) {
      ok = parse_versions(ext, h.tls13);
    } else if (type == ext_key_share) {
      ok = parse_key_share(ext, h.x25519);
    }
    if (!ok) {
      return false;
    }
  }
  return true;
}

}

Parsed parse(std::span<const std::uint8_t> stream) {
  Parsed out;
  std::vector<std::uint8_t> hs;
  std::size_t off = 0;
  std::size_t need = 0;
  while (true) {
    if (stream.size() - off < 5) {
      return out;
    }
    const auto* p = stream.data() + off;
    const std::size_t len = (std::size_t{p[3]} << 8) | p[4];
    if (p[0] != record_handshake || p[1] != 3 || p[2] > 4 || len == 0 || len > max_record) {
      out.status = Status::invalid;
      return out;
    }
    if (stream.size() - off - 5 < len) {
      return out;
    }
    hs.insert(hs.end(), p + 5, p + 5 + len);
    off += 5 + len;
    if (need == 0 && hs.size() >= 4) {
      if (hs[0] != type_client_hello) {
        out.status = Status::invalid;
        return out;
      }
      need = 4 + ((std::size_t{hs[1]} << 16) | (std::size_t{hs[2]} << 8) | hs[3]);
      if (need > max_hello || need < 4 + 38) {
        out.status = Status::invalid;
        return out;
      }
    }
    if (need != 0 && hs.size() >= need) {
      break;
    }
    if (hs.size() > max_hello) {
      out.status = Status::invalid;
      return out;
    }
  }
  if (!parse_body(std::span(hs).subspan(4, need - 4), out.hello)) {
    out.status = Status::invalid;
    return out;
  }
  out.status = Status::ok;
  out.consumed = off;
  return out;
}

}
