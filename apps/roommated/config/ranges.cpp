#define TOML_EXCEPTIONS 0
#include "config/ranges.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

#include <toml++/toml.hpp>

#include "config/toml_edit.hpp"
#include "core/base/ranges.hpp"
#include "fs.hpp"
#include "server/policy/catalog_index.hpp"
#include "server/policy/destination.hpp"

namespace roommated {

namespace {

std::string prefix_list(const std::vector<roommate::core::Prefix>& ps) {
  std::string s = "[";
  for (std::size_t i = 0; i < ps.size(); ++i) {
    s += (i ? ", \"" : "\"") + ps[i].str() + "\"";
  }
  return s + "]";
}

void extract_v4(std::string_view body, std::vector<roommate::core::Prefix>& out) {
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
        out.emplace_back(roommate::core::Ipv4Prefix{p->network(), p->len});
      }
    }
    i = j;
  }
}

void extract_v6(std::string_view body, std::vector<roommate::core::Prefix>& out) {
  constexpr std::string_view digits = "0123456789abcdefABCDEF:./";
  for (auto at = body.find_first_of(digits); at != std::string_view::npos;) {
    const auto end = std::min(body.find_first_not_of(digits, at), body.size());
    const auto p = roommate::core::Ipv6Prefix::parse(body.substr(at, end - at));
    const auto joined = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    if (p && p->len >= 16 && !roommate::server::special_v6(p->network()) && (at == 0 || !joined(body[at - 1])) &&
        (end == body.size() || !joined(body[end]))) {
      out.emplace_back(roommate::core::Ipv6Prefix{p->network(), p->len});
    }
    at = body.find_first_of(digits, end);
  }
}

}

std::vector<roommate::core::Prefix> extract_prefixes(std::string_view body, bool ipv6) {
  std::vector<roommate::core::Prefix> out;
  extract_v4(body, out);
  if (ipv6) {
    extract_v6(body, out);
  }
  return out;
}

namespace {

// Splits what is wider than the server takes.
template <typename Address, typename AddressPrefix>
void split_wide(const roommate::core::BasicRangeSet<Address, AddressPrefix>& set, std::uint8_t widest,
                std::vector<roommate::core::Prefix>& out) {
  for (const auto& p : set.to_prefixes()) {
    if (p.len >= widest) {
      out.emplace_back(p);
      continue;
    }
    for (AddressPrefix part{p.network(), widest};; part.addr.value = part.last().value + 1) {
      out.emplace_back(part);
      if (part.last() == p.last()) {
        break;
      }
    }
  }
}

template <typename Set>
double share(const Set& before, const Set& after) {
  auto gone = before;
  gone.subtract(after);
  auto added = after;
  added.subtract(before);
  return static_cast<double>(gone.size() + added.size()) / static_cast<double>(before.size());
}

roommate::core::IpSet set_of(const std::vector<roommate::core::Prefix>& in) {
  roommate::core::IpSet out;
  for (const auto& p : in) {
    out.add(p);
  }
  return out;
}

}

std::vector<roommate::core::Prefix> normalize(const std::vector<roommate::core::Prefix>& in) {
  const auto set = set_of(in);
  std::vector<roommate::core::Prefix> out;
  split_wide(set.v4, roommate::server::widest_prefix, out);
  split_wide(set.v6, roommate::server::widest_prefix6, out);
  return out;
}

double change_share(const std::vector<roommate::core::Prefix>& before,
                    const std::vector<roommate::core::Prefix>& after) {
  const auto a = set_of(before);
  const auto b = set_of(after);
  if (a.empty()) {
    return b.empty() ? 0.0 : 1.0;
  }
  return std::max(a.v4.empty() ? 0.0 : share(a.v4, b.v4), a.v6.empty() ? 0.0 : share(a.v6, b.v6));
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
            if (auto p = roommate::core::Prefix::parse(*v)) {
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
