#define TOML_EXCEPTIONS 0
#include "config/ranges.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

#include <toml++/toml.hpp>

#include "config/toml_edit.hpp"
#include "core/base/ranges.hpp"
#include "fs.hpp"

namespace roommated {

namespace {

std::string prefix_list(const std::vector<roommate::core::Ipv4Prefix>& ps) {
  std::string s = "[";
  for (std::size_t i = 0; i < ps.size(); ++i) {
    s += (i ? ", \"" : "\"") + ps[i].str() + "\"";
  }
  return s + "]";
}

}

std::vector<roommate::core::Ipv4Prefix> extract_prefixes(std::string_view body) {
  std::vector<roommate::core::Ipv4Prefix> out;
  std::size_t i = 0;
  while (i < body.size()) {
    if (!std::isdigit(static_cast<unsigned char>(body[i])) ||
        (i > 0 &&
         (std::isalnum(static_cast<unsigned char>(body[i - 1])) || body[i - 1] == '.' || body[i - 1] == ':'))) {
      ++i;
      continue;
    }
    std::size_t j = i;
    while (j < body.size() && (std::isdigit(static_cast<unsigned char>(body[j])) || body[j] == '.' || body[j] == '/')) {
      ++j;
    }
    const auto token = body.substr(i, j - i);
    const bool ends_cleanly =
        j >= body.size() || !(std::isalnum(static_cast<unsigned char>(body[j])) || body[j] == ':');
    if (ends_cleanly && token.find('/') != std::string_view::npos && std::count(token.begin(), token.end(), '.') == 3) {
      if (auto p = roommate::core::Ipv4Prefix::parse(token); p && p->len >= 8) {
        out.push_back(roommate::core::Ipv4Prefix{p->network(), p->len});
      }
    }
    i = j;
  }
  return out;
}

std::vector<roommate::core::Ipv4Prefix> normalize(const std::vector<roommate::core::Ipv4Prefix>& in) {
  roommate::core::RangeSet set;
  for (const auto& p : in) {
    set.add(p);
  }
  std::vector<roommate::core::Ipv4Prefix> out;
  for (const auto& p : set.to_prefixes()) {
    if (p.len >= 16) {
      out.push_back(p);
      continue;
    }
    const std::uint32_t step = 1u << 16;
    for (std::uint64_t a = p.network().value; a <= p.last().value; a += step) {
      out.push_back(roommate::core::Ipv4Prefix{roommate::core::Ipv4{static_cast<std::uint32_t>(a)}, 16});
    }
  }
  return out;
}

double change_share(const std::vector<roommate::core::Ipv4Prefix>& before,
                    const std::vector<roommate::core::Ipv4Prefix>& after) {
  roommate::core::RangeSet a;
  roommate::core::RangeSet b;
  for (const auto& p : before) {
    a.add(p);
  }
  for (const auto& p : after) {
    b.add(p);
  }
  if (a.empty()) {
    return b.empty() ? 0.0 : 1.0;
  }
  auto gone = a;
  gone.subtract(b);
  auto added = b;
  added.subtract(a);
  return static_cast<double>(gone.size() + added.size()) / static_cast<double>(a.size());
}

std::expected<RangesFile, AppError> load_ranges(const std::filesystem::path& path) {
  RangesFile out;
  if (!std::filesystem::exists(path)) {
    return out;
  }
  auto parsed = toml::parse_file(path.string());
  if (!parsed) {
    return std::unexpected(AppError{path.string(), "line " + std::to_string(parsed.error().source().begin.line),
                                    std::string(parsed.error().description())});
  }
  if (auto* services = parsed.table()["service"].as_table()) {
    for (const auto& [id, node] : *services) {
      const auto* t = node.as_table();
      if (t == nullptr) {
        continue;
      }
      RangesEntry e;
      e.updated = (*t)["updated"].value_or(std::int64_t{0});
      if (auto* arr = (*t)["prefixes"].as_array()) {
        for (const auto& x : *arr) {
          if (auto v = x.value<std::string>()) {
            if (auto p = roommate::core::Ipv4Prefix::parse(*v)) {
              e.prefixes.push_back(*p);
            }
          }
        }
      }
      e.list = (*t)["list"].value_or(std::string{});
      if (auto* arr = (*t)["domains"].as_array()) {
        for (const auto& x : *arr) {
          if (auto v = x.value<std::string>()) {
            e.domains.push_back(std::move(*v));
          }
        }
      }
      out[std::string(id.str())] = std::move(e);
    }
  }
  return out;
}

bool save_ranges(const std::filesystem::path& path, const RangesFile& in) {
  std::ostringstream o;
  for (const auto& [id, e] : in) {
    o << "[service." << id << "]\nupdated = " << e.updated << "\nprefixes = " << prefix_list(e.prefixes) << "\n";
    if (!e.list.empty()) {
      o << "list = " << toml_str(e.list) << "\ndomains = " << toml_strs(e.domains) << "\n";
    }
    o << "\n";
  }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  return roommate::app::write_file_like(path, o.str(), 0644);
}

const std::vector<std::string>& sites_now(const CatalogFile::Service& svc, const RangesEntry* saved) {
  const bool follows = saved != nullptr && !svc.list.empty() && saved->list == svc.list && !saved->domains.empty();
  return follows ? saved->domains : svc.domains;
}

void merge_ranges(CatalogFile& catalog, const RangesFile& ranges) {
  for (auto& svc : catalog.services) {
    const auto it = ranges.find(svc.id);
    if (it == ranges.end()) {
      continue;
    }
    svc.domains = std::vector<std::string>(sites_now(svc, &it->second));
    if (!svc.asns.empty() || !svc.ranges_urls.empty()) {
      svc.prefixes.insert(svc.prefixes.end(), it->second.prefixes.begin(), it->second.prefixes.end());
    }
  }
}

}
