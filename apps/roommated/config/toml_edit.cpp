#define TOML_EXCEPTIONS 0
#include "config/toml_edit.hpp"

#include <toml++/toml.hpp>

#include "core/base/text.hpp"

namespace roommated {

namespace {

using roommate::core::trim;

std::optional<std::string_view> header_name(std::string_view line) {
  line = trim(line);
  if (line.size() < 3 || line[0] != '[' || line[1] == '[') {
    return std::nullopt;
  }
  const auto close = line.find(']');
  if (close == std::string_view::npos) {
    return std::nullopt;
  }
  return trim(line.substr(1, close - 1));
}

bool is_header(std::string_view line) {
  line = trim(line);
  return !line.empty() && line[0] == '[';
}

std::optional<std::string_view> key_of(std::string_view line) {
  line = trim(line);
  const auto eq = line.find('=');
  if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string_view::npos) {
    return std::nullopt;
  }
  return trim(line.substr(0, eq));
}

struct Scan {
  int depth = 0;
  std::size_t comment = std::string_view::npos;
};

Scan scan_value(std::string_view s, int depth) {
  Scan r;
  r.depth = depth;
  char quote = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (quote != 0) {
      if (quote == '"' && c == '\\') {
        ++i;
      } else if (c == quote) {
        quote = 0;
      }
      continue;
    }
    if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '[' || c == '{') {
      ++r.depth;
    } else if (c == ']' || c == '}') {
      --r.depth;
    } else if (c == '#') {
      r.comment = i;
      return r;
    }
  }
  return r;
}

}

TomlText::TomlText(std::string_view text) {
  std::size_t start = 0;
  while (start < text.size()) {
    auto nl = text.find('\n', start);
    if (nl == std::string_view::npos) {
      nl = text.size();
    }
    lines_.emplace_back(text.substr(start, nl - start));
    start = nl + 1;
  }
}

std::string TomlText::text() const {
  std::string out;
  for (const auto& l : lines_) {
    out += l;
    out += '\n';
  }
  return out;
}

std::optional<std::size_t> TomlText::header(std::string_view section) const {
  for (std::size_t i = 0; i < lines_.size(); ++i) {
    if (auto n = header_name(lines_[i]); n && *n == section) {
      return i;
    }
  }
  return std::nullopt;
}

std::size_t TomlText::section_end(std::size_t h) const {
  std::size_t i = h + 1;
  while (i < lines_.size() && !is_header(lines_[i])) {
    ++i;
  }
  return i;
}

std::vector<std::string> TomlText::keys(std::string_view section) const {
  std::vector<std::string> out;
  const auto h = header(section);
  if (!h) {
    return out;
  }
  for (std::size_t i = *h + 1; i < section_end(*h); ++i) {
    if (auto k = key_of(lines_[i])) {
      out.emplace_back(*k);
      i = find(section, *k)->last;
    }
  }
  return out;
}

std::optional<TomlText::Span> TomlText::find(std::string_view section, std::string_view key) const {
  const auto h = header(section);
  if (!h) {
    return std::nullopt;
  }
  const auto end = section_end(*h);
  for (std::size_t i = *h + 1; i < end; ++i) {
    auto k = key_of(lines_[i]);
    if (!k || *k != key) {
      continue;
    }
    const std::string_view line = lines_[i];
    auto s = scan_value(line.substr(line.find('=') + 1), 0);
    std::size_t last = i;
    while (s.depth > 0 && last + 1 < end) {
      ++last;
      s = scan_value(lines_[last], s.depth);
    }
    return Span{i, last};
  }
  return std::nullopt;
}

std::optional<std::string> TomlText::raw(std::string_view section, std::string_view key) const {
  const auto sp = find(section, key);
  if (!sp) {
    return std::nullopt;
  }
  std::string v;
  for (std::size_t i = sp->first; i <= sp->last; ++i) {
    std::string_view l = lines_[i];
    if (i == sp->first) {
      l = l.substr(l.find('=') + 1);
    }
    if (auto c = scan_value(l, 1).comment; c != std::string_view::npos) {
      l = l.substr(0, c);
    }
    if (!v.empty()) {
      v += ' ';
    }
    v += trim(l);
  }
  return v;
}

void TomlText::set(std::string_view section, std::string_view key, const std::string& value) {
  std::string line = std::string(key) + " = " + value;
  if (const auto sp = find(section, key)) {
    const std::string_view last = lines_[sp->last];
    const auto from = sp->first == sp->last ? last.find('=') + 1 : 0;
    const auto c = scan_value(last.substr(from), sp->first == sp->last ? 0 : 1).comment;
    if (c != std::string_view::npos) {
      line += "  ";
      line += last.substr(from + c);
    }
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(sp->first + 1),
                 lines_.begin() + static_cast<std::ptrdiff_t>(sp->last + 1));
    lines_[sp->first] = line;
    return;
  }
  auto h = header(section);
  if (!h) {
    while (!lines_.empty() && trim(lines_.back()).empty()) {
      lines_.pop_back();
    }
    if (!lines_.empty()) {
      lines_.emplace_back();
    }
    lines_.push_back("[" + std::string(section) + "]");
    lines_.push_back(line);
    return;
  }
  std::size_t at = *h + 1;
  if (key != "enabled") {
    const auto end = section_end(*h);
    for (std::size_t i = *h + 1; i < end; ++i) {
      if (key_of(lines_[i])) {
        at = find(section, *key_of(lines_[i]))->last + 1;
      }
    }
  }
  lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at), line);
}

void TomlText::remove(std::string_view section, std::string_view key) {
  if (const auto sp = find(section, key)) {
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(sp->first),
                 lines_.begin() + static_cast<std::ptrdiff_t>(sp->last + 1));
  }
}

std::string toml_str(std::string_view s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
    }
    out += c;
  }
  return out + "\"";
}

std::string toml_strs(const std::vector<std::string>& v) {
  std::string out = "[";
  for (const auto& s : v) {
    out += (out.size() > 1 ? ", " : "") + toml_str(s);
  }
  return out + "]";
}

}
