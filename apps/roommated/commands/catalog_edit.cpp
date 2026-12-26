#define TOML_EXCEPTIONS 0
#include "commands/catalog_edit.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <functional>
#include <optional>
#include <set>
#include <type_traits>

#include <toml++/toml.hpp>

#include "commands/json_out.hpp"
#include "config/community_lists.hpp"
#include "config/edit_lock.hpp"
#include "config/ranges.hpp"
#include "config/toml_edit.hpp"
#include "core/base/net.hpp"
#include "core/base/text.hpp"
#include "core/wire/proto.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "server/policy/catalog_index.hpp"
#include "server/policy/destination.hpp"
#include "service/control.hpp"

namespace roommated {

namespace {

using roommate::core::ascii_lower;
using roommate::core::Ip;
using roommate::core::Prefix;

constexpr std::size_t max_name = 100;
constexpr const char* empty_catalog =
    "# Services that clients can send through the VPN. See docs/server.md.\n\nversion = \"1\"\n";

bool digit(char c) { return c >= '0' && c <= '9'; }

// Keeps the first of those with the same key, and the order.
template <typename T, typename Key = std::identity>
void drop_repeated(std::vector<T>& all, Key key = {}) {
  std::set<std::decay_t<std::invoke_result_t<Key, const T&>>> seen;
  std::erase_if(all, [&](const T& v) { return !seen.insert(std::invoke(key, v)).second; });
}

// "AS64500"
std::optional<std::uint32_t> network_number(std::string_view lower) {
  if (!lower.starts_with("as")) {
    return std::nullopt;
  }
  lower.remove_prefix(2);
  std::uint32_t n = 0;
  const auto [end, ec] = std::from_chars(lower.data(), lower.data() + lower.size(), n);
  if (ec != std::errc() || end != lower.data() + lower.size() || n == 0) {
    return std::nullopt;
  }
  return n;
}

// The site a name or a pasted link is about, or empty.
std::string site_of(std::string_view s) {
  if (const auto scheme = s.find("://"); scheme != std::string_view::npos) {
    s.remove_prefix(scheme + 3);
  }
  s = s.substr(0, s.find_first_of("/?#"));
  if (const auto colon = s.find(':'); colon != std::string_view::npos) {
    if (!roommate::core::parse_port(s.substr(colon + 1))) {
      return {};
    }
    s = s.substr(0, colon);
  }
  if (s.starts_with("*.")) {
    s.remove_prefix(2);
  }
  auto host = roommate::core::normalize_domain(s);
  // Subdomains are included, so the name without www. covers both.
  if (host.starts_with("www.") && roommate::core::valid_host_name(host.substr(4))) {
    host.erase(0, 4);
  }
  // A last label of digits is a mistyped address, not a name.
  const auto last = std::string_view(host).substr(host.rfind('.') + 1);
  if (!roommate::core::valid_host_name(host) || std::all_of(last.begin(), last.end(), digit)) {
    return {};
  }
  return host;
}

std::optional<std::string> add_address(CatalogFile::Service& to, std::string_view word) {
  const auto lower = ascii_lower(word);
  if (const auto n = network_number(lower)) {
    to.asns.push_back(*n);
    return std::nullopt;
  }
  auto range = Prefix::parse(lower);
  if (const auto one = Ip::parse(lower)) {
    range = Prefix(*one);
  }
  if (range) {
    if (range->addr.is_v6() && roommate::server::special(range->network())) {
      return std::string(word) + " is not on the public internet";
    }
    // The server skips wider ones.
    const auto widest = range->is_v4() ? roommate::server::widest_prefix : roommate::server::widest_prefix6;
    if (range->len < widest) {
      return std::string(word) + " is too wide: use ranges of /" + std::to_string(widest) + " or smaller";
    }
    to.prefixes.push_back(Prefix(range->network(), range->len));
    return std::nullopt;
  }
  auto site = site_of(lower);
  if (site.empty()) {
    return "\"" + std::string(word) +
           "\" is not a site (example.com), an address or range (203.0.113.0/24) or a network number (AS64500)";
  }
  to.domains.push_back(std::move(site));
  return std::nullopt;
}

// Short, for clients and for ranges.toml: from the name, else from the first site.
std::string id_from(const CatalogFile::Service& svc, const CatalogFile& catalog) {
  const auto plain = [](std::string_view s) {
    std::string out;
    for (const char c : ascii_lower(s)) {
      if (digit(c) || (c >= 'a' && c <= 'z')) {
        out += c;
      } else if (!out.empty() && out.back() != '-') {
        out += '-';
      }
    }
    while (!out.empty() && out.back() == '-') {
      out.pop_back();
    }
    return out;
  };
  auto base = plain(svc.name);
  if (base.empty() && !svc.domains.empty()) {
    base = plain(svc.domains.front());
  }
  if (base.empty()) {
    base = "service";
  }
  auto id = base;
  for (int n = 2; std::any_of(catalog.services.begin(), catalog.services.end(),
                              [&](const CatalogFile::Service& s) { return s.id == id; });
       ++n) {
    id = base + "-" + std::to_string(n);
  }
  return id;
}

std::string render(const CatalogFile::Service& svc) {
  std::string out = "\n[[service]]\nid = " + toml_str(svc.id) + "\nname = " + toml_str(svc.name) + "\n";
  if (!svc.domains.empty()) {
    out += "domains = " + toml_strs(svc.domains) + "\n";
  }
  if (!svc.list.empty()) {
    out += "list = " + toml_str(svc.list) + "\n";
  }
  if (!svc.asns.empty()) {
    std::string list;
    for (const auto n : svc.asns) {
      list += (list.empty() ? "" : ", ") + std::to_string(n);
    }
    out += "asn = [" + list + "]\n";
  }
  if (!svc.prefixes.empty()) {
    std::vector<std::string> list;
    for (const auto& p : svc.prefixes) {
      list.push_back(p.str());
    }
    out += "prefixes = " + toml_strs(list) + "\n";
  }
  return out;
}

}

std::expected<CatalogAddition, std::string> add_service(std::string_view text, const std::filesystem::path& path,
                                                        std::string_view name, std::string_view addresses,
                                                        std::string_view list) {
  const auto catalog = parse_catalog(text, path);
  if (!catalog) {
    return std::unexpected(catalog.error().text());
  }
  CatalogFile::Service svc;
  svc.name = std::string(roommate::core::trim(name));
  if (svc.name.empty() || svc.name.size() > max_name ||
      std::any_of(svc.name.begin(), svc.name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; })) {
    return std::unexpected("the name must be one line of 1-" + std::to_string(max_name) + " bytes");
  }
  for (const auto& s : catalog->services) {
    if (ascii_lower(s.name) == ascii_lower(svc.name)) {
      return std::unexpected(s.name + " is already in the list");
    }
  }
  constexpr std::string_view separators = ", ;\t\r\n";
  for (auto at = addresses.find_first_not_of(separators); at != std::string_view::npos;) {
    const auto end = addresses.find_first_of(separators, at);
    if (auto problem = add_address(svc, addresses.substr(at, end - at))) {
      return std::unexpected(std::move(*problem));
    }
    at = addresses.find_first_not_of(separators, end);
  }
  drop_repeated(svc.domains);
  drop_repeated(svc.asns);
  drop_repeated(svc.prefixes, &Prefix::str);
  if (!list.empty() && !valid_list_id(list)) {
    return std::unexpected("\"" + std::string(list) + "\" is not the name of a community list");
  }
  svc.list = std::string(list);
  if (svc.domains.empty() && svc.asns.empty() && svc.prefixes.empty() && svc.list.empty()) {
    return std::unexpected("give at least one site or address");
  }
  svc.id = id_from(svc, *catalog);
  std::string out(text);
  if (!out.empty() && out.back() != '\n') {
    out += '\n';
  }
  out += render(svc);
  // Whatever was typed, the server must be able to read the file back.
  if (const auto after = parse_catalog(out, path); !after) {
    return std::unexpected("cannot add it: " + after.error().text());
  } else if (after->services.size() != catalog->services.size() + 1) {
    return std::unexpected("cannot add to " + path.string() + ": its services are not written as [[service]]");
  }
  return CatalogAddition{std::move(out), std::move(svc)};
}

namespace {

std::vector<std::string_view> lines_of(std::string_view text) {
  std::vector<std::string_view> out;
  while (!text.empty()) {
    const auto eol = text.find('\n');
    const auto size = eol == std::string_view::npos ? text.size() : eol + 1;
    out.push_back(text.substr(0, size));
    text.remove_prefix(size);
  }
  return out;
}

bool same(const CatalogFile::Service& a, const CatalogFile::Service& b) {
  return a.id == b.id && a.name == b.name && a.selected == b.selected && a.reviewed == b.reviewed &&
         a.domains == b.domains && a.prefixes == b.prefixes && a.asns == b.asns && a.ranges_urls == b.ranges_urls &&
         a.list == b.list;
}

// The first line of a table's header, counted from 0.
std::size_t header_line(const toml::table& t) { return t.source().begin.line - 1; }

}

std::expected<std::string, std::string> remove_service(std::string_view text, const std::filesystem::path& path,
                                                       std::string_view id) {
  auto want = parse_catalog(text, path);
  if (!want) {
    return std::unexpected(want.error().text());
  }
  const auto found = std::find_if(want->services.begin(), want->services.end(),
                                  [&](const CatalogFile::Service& s) { return s.id == id; });
  if (found == want->services.end()) {
    return std::unexpected("there is no service \"" + std::string(id) + "\" in the list");
  }
  const auto by_hand = [&] {
    return std::unexpected("cannot remove it from " + path.string() + " safely: edit the file by hand");
  };
  const auto parsed = toml::parse(text, path.string());
  const auto& root = parsed.table();
  const auto& services = *root["service"].as_array();
  const auto& mine = *services.get(static_cast<std::size_t>(found - want->services.begin()))->as_table();
  if (mine.is_inline()) {
    return by_hand();
  }
  const auto lines = lines_of(text);
  const auto first = header_line(mine);
  auto last = lines.size();
  const auto ends_before = [&](const toml::node& other) {
    if (const auto* t = other.as_table(); t != nullptr && !t->is_inline() && header_line(*t) > first) {
      last = std::min(last, header_line(*t));
    }
  };
  for (const auto& [key, node] : root) {
    ends_before(node);
    if (const auto* list = node.as_array()) {
      for (const auto& item : *list) {
        ends_before(item);
      }
    }
  }
  if (first >= lines.size() || !roommate::core::trim(lines[first]).starts_with("[[")) {
    return by_hand();
  }
  // Comments above the next service are about that one.
  const auto blank = [&](std::size_t i) { return roommate::core::trim(lines[i]).empty(); };
  while (last > first + 1 && (blank(last - 1) || roommate::core::trim(lines[last - 1]).starts_with("#"))) {
    --last;
  }
  if (last < lines.size() && blank(last) && (first == 0 || blank(first - 1))) {
    ++last;
  }
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (i < first || i >= last) {
      out += lines[i];
    }
  }
  // Whatever the file looks like, only this service may be gone.
  want->services.erase(found);
  const auto after = parse_catalog(out, path);
  if (!after || after->version != want->version ||
      !std::equal(after->services.begin(), after->services.end(), want->services.begin(), want->services.end(), same)) {
    return by_hand();
  }
  return out;
}

roommate::admin::ServiceDoc service_doc(const CatalogFile::Service& svc, const RangesEntry* saved) {
  roommate::admin::ServiceDoc d;
  d.id = svc.id;
  d.name = svc.name;
  d.fallback = svc.selected;
  d.domains = sites_now(svc, saved);
  d.prefixes = svc.prefixes.size();
  d.downloads = !svc.asns.empty() || !svc.ranges_urls.empty();
  if (saved != nullptr) {
    d.ranges = saved->prefixes.size();
    d.updated = saved->updated;
  }
  for (const auto n : svc.asns) {
    d.addresses.push_back("AS" + std::to_string(n));
  }
  for (const auto& p : svc.prefixes) {
    d.addresses.push_back(p.str());
  }
  d.list = svc.list;
  return d;
}

std::size_t client_size(CatalogFile file, const RangesFile& ranges) {
  merge_ranges(file, ranges);
  roommate::server::Catalog catalog;
  catalog.version = file.version;
  catalog.services.assign(file.services.begin(), file.services.end());
  // Two messages must fit: the list, and the address ranges, where an IPv6 one can take more room than in the list.
  constexpr std::size_t range_size = 1 + 4 + 4 + 1;
  constexpr std::size_t range_size6 = 1 + 16 + 16 + 1;
  std::size_t ranges_size = 0;
  for (const auto& svc : catalog.services) {
    for (const auto& p : svc.prefixes) {
      ranges_size += p.is_v4() ? range_size : range_size6;
    }
  }
  const auto index = roommate::server::CatalogIndex::build(&catalog, nullptr, true);
  return std::max(roommate::core::proto::encode(index.wire()).size(), ranges_size);
}

int catalog_add_command(const std::filesystem::path& config_path, std::string_view name, std::string_view addresses,
                        std::string_view list, bool as_json) {
  const auto fail = [&](const std::string& message, int code) {
    if (as_json) {
      return json::fail("", message, code);
    }
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return code;
  };
  const auto lock = lock_edits(config_path);
  if (!lock) {
    return fail(lock.error(), roommate::app::exit_runtime);
  }
  const auto cfg = load_sources_config(config_path);
  if (!cfg) {
    return fail(cfg.error().text(), roommate::app::exit_config);
  }
  std::string text = empty_catalog;
  if (std::error_code ec; std::filesystem::exists(cfg->catalog, ec) || ec) {
    auto now = roommate::app::read_file(cfg->catalog);
    if (!now) {
      return fail("cannot read " + cfg->catalog.string(), roommate::app::exit_runtime);
    }
    text = std::move(*now);
  }
  const auto added = add_service(text, cfg->catalog, name, addresses, list);
  if (!added) {
    return fail(added.error(), roommate::app::exit_config);
  }
  const auto size =
      client_size(*parse_catalog(added->text, cfg->catalog), load_ranges(cfg->ranges).value_or(RangesFile{}));
  if (size > max_client_size) {
    return fail("with " + added->service.name + " the list of services would be too long for clients (" +
                    std::to_string(size / 1024) + " KB, at most " + std::to_string(max_client_size / 1024) +
                    "): add fewer sites, or remove other services",
                roommate::app::exit_config);
  }
  if (!roommate::app::write_file_like(cfg->catalog, added->text, 0644)) {
    return fail("cannot write " + cfg->catalog.string(), roommate::app::exit_runtime);
  }
  const auto applied = apply_change(cfg->control, "catalog");
  const auto& svc = added->service;
  if (as_json) {
    json::print(roommate::admin::ServiceAddedDoc{service_doc(svc, nullptr), json::applied_doc(applied)});
  } else {
    std::fprintf(stderr, "%s added as %s; %s\n", svc.name.c_str(), svc.id.c_str(), applied.text.c_str());
    if (!svc.asns.empty() || !svc.list.empty()) {
      std::fprintf(stderr,
                   "Its %s come with the next daily download; to get them now: "
                   "roommated catalog refresh\n",
                   svc.asns.empty() ? "current sites" : "address ranges");
    }
  }
  return applied.ok ? roommate::app::exit_ok : roommate::app::exit_runtime;
}

// A later service with the same id must not start with what was downloaded for this one.
static void forget_downloads(const std::filesystem::path& ranges, const std::string& id) {
  if (const auto now = load_ranges(ranges); !now || !now->contains(id)) {
    return;
  }
  const auto lock = lock_edits(ranges);
  auto saved = load_ranges(ranges);
  if (!lock || !saved || saved->erase(id) == 0 || !save_ranges(ranges, *saved)) {
    std::fprintf(stderr, "warning: cannot remove its downloads from %s\n", ranges.c_str());
  }
}

int catalog_remove_command(const std::filesystem::path& config_path, std::string_view id, bool as_json) {
  const auto fail = [&](const std::string& message, int code) {
    if (as_json) {
      return json::fail("", message, code);
    }
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return code;
  };
  const auto lock = lock_edits(config_path);
  if (!lock) {
    return fail(lock.error(), roommate::app::exit_runtime);
  }
  const auto cfg = load_sources_config(config_path);
  if (!cfg) {
    return fail(cfg.error().text(), roommate::app::exit_config);
  }
  const auto text = roommate::app::read_file(cfg->catalog);
  if (!text) {
    return fail("cannot read " + cfg->catalog.string(), roommate::app::exit_runtime);
  }
  const auto rest = remove_service(*text, cfg->catalog, id);
  if (!rest) {
    return fail(rest.error(), roommate::app::exit_config);
  }
  if (!roommate::app::write_file_like(cfg->catalog, *rest, 0644)) {
    return fail("cannot write " + cfg->catalog.string(), roommate::app::exit_runtime);
  }
  forget_downloads(cfg->ranges, std::string(id));
  const auto applied = apply_change(cfg->control, "catalog");
  if (as_json) {
    json::print(roommate::admin::ServiceRemovedDoc{std::string(id), json::applied_doc(applied)});
  } else {
    std::fprintf(stderr, "%s removed; %s\n", std::string(id).c_str(), applied.text.c_str());
  }
  return applied.ok ? roommate::app::exit_ok : roommate::app::exit_runtime;
}

}
