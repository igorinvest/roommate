#include "config/community_lists.hpp"

#include <algorithm>
#include <optional>
#include <set>

#include "core/base/text.hpp"

namespace roommated {

namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }

// The site in "domain:spotify.com:@tag" or "full:spotify.com", or empty (regexp: and keyword: name no site).
std::string site_in(std::string_view entry) {
  const auto colon = entry.find(':');
  const auto kind = entry.substr(0, colon);
  if (colon == std::string_view::npos || (kind != "domain" && kind != "full")) {
    return {};
  }
  entry.remove_prefix(colon + 1);
  auto site = roommate::core::ascii_lower(entry.substr(0, entry.find(':')));
  const auto last = std::string_view(site).substr(site.rfind('.') + 1);
  if (!roommate::core::valid_host_name(site) || std::all_of(last.begin(), last.end(), digit)) {
    return {};
  }
  return site;
}

bool below_another(std::string_view site, const std::set<std::string, std::less<>>& sites) {
  for (auto dot = site.find('.'); dot != std::string_view::npos; dot = site.find('.')) {
    site.remove_prefix(dot + 1);
    if (sites.contains(site)) {
      return true;
    }
  }
  return false;
}

}

bool valid_list_id(std::string_view id) {
  return !id.empty() && id.size() <= 100 && std::all_of(id.begin(), id.end(), [](char c) {
    return digit(c) || (c >= 'a' && c <= 'z') || c == '-' || c == '!' || c == '_' || c == '.';
  });
}

// Two kinds of lines matter:
//   - name: "spotify"
//       - "domain:spotify.com:@tag"
std::expected<std::vector<std::string>, std::string> community_sites(std::string_view file, std::string_view id) {
  std::set<std::string, std::less<>> sites;
  bool found = false;
  bool inside = false;
  while (!file.empty()) {
    const auto eol = file.find('\n');
    const auto line = file.substr(0, eol);
    file.remove_prefix(eol == std::string_view::npos ? file.size() : eol + 1);
    const auto open = line.find('"');
    const auto close = open == std::string_view::npos ? open : line.find('"', open + 1);
    if (close == std::string_view::npos || line.find('"', close + 1) != std::string_view::npos) {
      continue;
    }
    const auto before = line.substr(0, open);
    const auto text = line.substr(open + 1, close - open - 1);
    if (before == "  - name: ") {
      if (inside) {
        break;
      }
      inside = text == id;
      found = found || inside;
    } else if (inside && before.find_first_not_of(" -") == std::string_view::npos) {
      if (auto site = site_in(text); !site.empty()) {
        sites.insert(std::move(site));
      }
    }
  }
  if (!found) {
    return std::unexpected("there is no community list \"" + std::string(id) + "\"");
  }
  std::vector<std::string> out;
  std::copy_if(sites.begin(), sites.end(), std::back_inserter(out),
               [&](const std::string& s) { return !below_another(s, sites); });
  if (out.empty()) {
    return std::unexpected("the community list \"" + std::string(id) + "\" has no sites");
  }
  if (out.size() > max_community_sites) {
    return std::unexpected("the community list \"" + std::string(id) + "\" has more than " +
                           std::to_string(max_community_sites) + " sites");
  }
  return out;
}

double missing_share(const std::vector<std::string>& before, const std::vector<std::string>& after) {
  if (before.empty()) {
    return 0.0;
  }
  const std::set<std::string_view> now(after.begin(), after.end());
  const auto gone = std::count_if(before.begin(), before.end(), [&](const auto& s) { return !now.contains(s); });
  return static_cast<double>(gone) / static_cast<double>(before.size());
}

}
