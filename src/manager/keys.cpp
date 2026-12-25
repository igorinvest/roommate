#include "manager/keys.hpp"

#include <algorithm>

#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"

namespace roommate::manager {

namespace {

std::span<const std::uint8_t> as_bytes(std::string_view s) {
  return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

void put_u32(std::string& out, std::size_t v) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out += static_cast<char>((v >> static_cast<unsigned>(shift)) & 0xff);
  }
}

void put_string(std::string& out, std::string_view s) {
  put_u32(out, s.size());
  out += s;
}

// An unsigned big-endian number as an SSH mpint: no leading zeros, one zero first if the top bit is
// set.
void put_mpint(std::string& out, std::span<const std::uint8_t> n) {
  while (!n.empty() && n.front() == 0) {
    n = n.subspan(1);
  }
  std::string v;
  if (!n.empty() && (n.front() & 0x80) != 0) {
    v += '\0';
  }
  v.append(reinterpret_cast<const char*>(n.data()), n.size());
  put_string(out, v);
}

// One DER INTEGER at `at`; moves `at` past it.
std::optional<std::span<const std::uint8_t>> der_integer(std::span<const std::uint8_t> der, std::size_t& at) {
  if (at + 2 > der.size() || der[at] != 0x02) {
    return std::nullopt;
  }
  const std::size_t len = der[at + 1];
  if (len > 0x7f || at + 2 + len > der.size()) {
    return std::nullopt;
  }
  auto v = der.subspan(at + 2, len);
  at += 2 + len;
  return v;
}

}

std::string fingerprint_of_hash(std::span<const std::uint8_t> sha256) {
  auto b64 = core::base64::encode(sha256);
  while (!b64.empty() && b64.back() == '=') {
    b64.pop_back();
  }
  return "SHA256:" + b64;
}

std::string fingerprint_of_blob(std::string_view blob) {
  const auto h = core::crypto::sha256(as_bytes(blob));
  return fingerprint_of_hash(h);
}

std::string p256_blob(std::span<const std::uint8_t, 65> point) {
  std::string out;
  put_string(out, "ecdsa-sha2-nistp256");
  put_string(out, "nistp256");
  put_string(out, std::string_view(reinterpret_cast<const char*>(point.data()), point.size()));
  return out;
}

std::optional<std::string> ssh_ecdsa_signature(std::span<const std::uint8_t> der) {
  // SEQUENCE { INTEGER r, INTEGER s }, short lengths (P-256 signatures are at most 72 bytes).
  if (der.size() < 8 || der[0] != 0x30 || der[1] > 0x7f || std::size_t{der[1]} + 2 != der.size()) {
    return std::nullopt;
  }
  std::size_t at = 2;
  auto r = der_integer(der, at);
  auto s = r ? der_integer(der, at) : std::nullopt;
  if (!r || !s || at != der.size()) {
    return std::nullopt;
  }
  std::string out;
  put_mpint(out, *r);
  put_mpint(out, *s);
  return out;
}

std::string public_line(std::string_view blob, std::string_view comment) {
  const std::size_t type_len = blob.size() >= 4 ? (std::size_t{static_cast<std::uint8_t>(blob[0])} << 24 |
                                                   std::size_t{static_cast<std::uint8_t>(blob[1])} << 16 |
                                                   std::size_t{static_cast<std::uint8_t>(blob[2])} << 8 |
                                                   std::size_t{static_cast<std::uint8_t>(blob[3])})
                                                : 0;
  const auto type = type_len + 4 <= blob.size() ? blob.substr(4, type_len) : std::string_view("ssh");
  std::string line(type);
  line += ' ';
  line += core::base64::encode(as_bytes(blob));
  if (!comment.empty()) {
    line += ' ';
    line += comment;
  }
  return line;
}

std::string app_key_comment(std::string_view device, std::string_view date) {
  std::string name;
  for (const char c : device) {
    name += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
  }
  while (!name.empty() && name.back() == ' ') {
    name.pop_back();
  }
  return std::string(app_label) + " " + (name.empty() ? std::string("device") : name) + " " + std::string(date);
}

std::string limited_line(std::string_view line) {
  return "command=\"/usr/sbin/roommated remote\",restrict " + std::string(line);
}

namespace {

constexpr std::array<std::string_view, 8> key_types{"ssh-ed25519",
                                                    "ssh-rsa",
                                                    "ecdsa-sha2-nistp256",
                                                    "ecdsa-sha2-nistp384",
                                                    "ecdsa-sha2-nistp521",
                                                    "sk-ssh-ed25519@openssh.com",
                                                    "sk-ecdsa-sha2-nistp256@openssh.com",
                                                    "ssh-dss"};

KeyLine parse_line(std::string_view text) {
  KeyLine k;
  k.text = std::string(text);
  auto t = text;
  while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) {
    t.remove_prefix(1);
  }
  if (t.empty() || t.front() == '#') {
    return k;
  }
  // Words outside double quotes: options come first and may hold quoted spaces.
  struct Word {
    std::size_t at;
    std::string_view text;
  };
  std::vector<Word> words;
  bool quoted = false;
  std::size_t start = 0;
  for (std::size_t i = 0; i <= t.size(); ++i) {
    const bool end = i == t.size();
    if (!end && t[i] == '"') {
      quoted = !quoted;
    }
    if (end || (!quoted && (t[i] == ' ' || t[i] == '\t'))) {
      if (start < i) {
        words.push_back({start, t.substr(start, i - start)});
      }
      start = i + 1;
    }
  }
  for (std::size_t w = 0; w + 1 < words.size(); ++w) {
    if (std::find(key_types.begin(), key_types.end(), words[w].text) == key_types.end()) {
      continue;
    }
    auto blob = core::base64::decode(words[w + 1].text);
    if (!blob) {
      return k;
    }
    k.type = std::string(words[w].text);
    k.blob.assign(blob->begin(), blob->end());
    k.options = w > 0 ? std::string(t.substr(0, words[w - 1].at + words[w - 1].text.size())) : std::string();
    if (w + 2 < words.size()) {
      auto comment = t.substr(words[w + 2].at);
      while (!comment.empty() && (comment.back() == ' ' || comment.back() == '\r')) {
        comment.remove_suffix(1);
      }
      k.comment = std::string(comment);
    }
    return k;
  }
  return k;
}

}

std::vector<KeyLine> parse_authorized_keys(std::string_view text) {
  std::vector<KeyLine> out;
  while (!text.empty()) {
    const auto nl = text.find('\n');
    out.push_back(parse_line(text.substr(0, nl)));
    if (nl == std::string_view::npos) {
      break;
    }
    text.remove_prefix(nl + 1);
  }
  return out;
}

std::string render_authorized_keys(const std::vector<KeyLine>& lines) {
  std::string out;
  for (const auto& l : lines) {
    out += l.text;
    out += '\n';
  }
  return out;
}

}
