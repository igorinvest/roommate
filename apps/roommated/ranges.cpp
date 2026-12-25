#define TOML_EXCEPTIONS 0
#include "ranges.hpp"

#include "control.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>

#include <toml++/toml.hpp>

#include "edit_lock.hpp"
#include "exit_codes.hpp"
#include "json_out.hpp"
#include "fs.hpp"
#include "net_client.hpp"
#include "core/base/ranges.hpp"
#include "core/base/text.hpp"

namespace roommated {

namespace {

constexpr std::size_t max_body = 16u << 20;
constexpr std::size_t max_prefixes = 4096;
constexpr double max_change = 0.5;

struct Url {
  std::string host;
  std::uint16_t port = 443;
  std::string target = "/";
};

std::optional<Url> parse_url(std::string_view s) {
  constexpr std::string_view scheme = "https://";
  if (!s.starts_with(scheme)) {
    return std::nullopt;
  }
  s.remove_prefix(scheme.size());
  Url u;
  const auto slash = s.find('/');
  std::string_view authority = s.substr(0, slash);
  if (slash != std::string_view::npos) {
    u.target = std::string(s.substr(slash));
  }
  if (const auto colon = authority.rfind(':'); colon != std::string_view::npos) {
    auto port = roommate::core::parse_port(authority.substr(colon + 1));
    if (!port) {
      return std::nullopt;
    }
    u.port = *port;
    authority = authority.substr(0, colon);
  }
  if (authority.empty()) {
    return std::nullopt;
  }
  u.host = std::string(authority);
  return u;
}

std::optional<std::string> dechunk(std::string_view body) {
  std::string out;
  while (true) {
    const auto eol = body.find("\r\n");
    if (eol == std::string_view::npos) {
      return std::nullopt;
    }
    std::size_t n = 0;
    try {
      n = std::stoul(std::string(body.substr(0, eol)), nullptr, 16);
    } catch (...) {
      return std::nullopt;
    }
    body.remove_prefix(eol + 2);
    if (n == 0) {
      return out;
    }
    if (body.size() < n + 2) {
      return std::nullopt;
    }
    out.append(body.substr(0, n));
    body.remove_prefix(n + 2);
  }
}

std::optional<std::string> https_get(const std::string& url, const std::filesystem::path& ca, std::string& error) {
  auto u = parse_url(url);
  if (!u) {
    error = "bad URL";
    return std::nullopt;
  }
  auto conn = roommate::app::Connection::to_host(u->host, u->port, std::chrono::seconds(20), error);
  const roommate::app::TlsVerify verify{ca};
  if (!conn.open() || !conn.start_tls(u->host, &verify, error)) {
    return std::nullopt;
  }
  const std::string req = "GET " + u->target + " HTTP/1.1\r\nHost: " + u->host +
                          (u->port == 443 ? "" : ":" + std::to_string(u->port)) +
                          "\r\nUser-Agent: roommated\r\nAccept: */*\r\nConnection: close\r\n\r\n";
  if (!conn.send(req)) {
    error = "cannot send request";
    return std::nullopt;
  }
  std::string raw;
  if (!conn.read_all(raw, max_body)) {
    error = "response too large";
    return std::nullopt;
  }
  const auto head_end = raw.find("\r\n\r\n");
  if (head_end == std::string::npos || !raw.starts_with("HTTP/1.")) {
    error = "malformed response";
    return std::nullopt;
  }
  const auto sp = raw.find(' ');
  const int status = sp != std::string::npos ? std::atoi(raw.c_str() + sp + 1) : 0;
  if (status != 200) {
    error = "HTTP status " + std::to_string(status);
    return std::nullopt;
  }
  const std::string head = roommate::core::ascii_lower(std::string_view(raw).substr(0, head_end));
  std::string body = raw.substr(head_end + 4);
  if (head.find("transfer-encoding: chunked") != std::string::npos) {
    auto d = dechunk(body);
    if (!d) {
      error = "malformed chunked response";
      return std::nullopt;
    }
    body = std::move(*d);
  }
  return body;
}

std::string replace_all(std::string s, std::string_view from, const std::string& to) {
  for (auto p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size())) {
    s.replace(p, from.size(), to);
  }
  return s;
}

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
        (i > 0 && (std::isalnum(static_cast<unsigned char>(body[i - 1])) || body[i - 1] == '.' || body[i - 1] == ':'))) {
      ++i;
      continue;
    }
    std::size_t j = i;
    while (j < body.size() && (std::isdigit(static_cast<unsigned char>(body[j])) || body[j] == '.' || body[j] == '/')) {
      ++j;
    }
    const auto token = body.substr(i, j - i);
    const bool ends_cleanly = j >= body.size() || !(std::isalnum(static_cast<unsigned char>(body[j])) || body[j] == ':');
    if (ends_cleanly && token.find('/') != std::string_view::npos &&
        std::count(token.begin(), token.end(), '.') == 3) {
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

double change_share(const std::vector<roommate::core::Ipv4Prefix>& before, const std::vector<roommate::core::Ipv4Prefix>& after) {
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
      out[std::string(id.str())] = std::move(e);
    }
  }
  return out;
}

bool save_ranges(const std::filesystem::path& path, const RangesFile& in) {
  std::ostringstream o;
  for (const auto& [id, e] : in) {
    o << "[service." << id << "]\nupdated = " << e.updated << "\nprefixes = " << prefix_list(e.prefixes) << "\n\n";
  }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  return roommate::app::write_file_like(path, o.str(), 0644);
}

void merge_ranges(CatalogFile& catalog, const RangesFile& ranges) {
  for (auto& svc : catalog.services) {
    if (svc.asns.empty() && svc.ranges_urls.empty()) {
      continue;
    }
    if (auto it = ranges.find(svc.id); it != ranges.end()) {
      svc.prefixes.insert(svc.prefixes.end(), it->second.prefixes.begin(), it->second.prefixes.end());
    }
  }
}

namespace catalog_docs {

int catalog_usage() {
  std::fprintf(stderr,
               "usage: roommated [-c CONFIG] catalog list\n"
               "       roommated [-c CONFIG] catalog refresh [--accept]\n"
               "Each takes --json: one JSON object on stdout, for programs.\n");
  return roommate::app::exit_usage;
}

using roommate::admin::CatalogDoc;
using roommate::admin::RefreshDoc;
using roommate::admin::ApplyState;
using roommate::admin::RefreshedDoc;
using roommate::admin::RefreshResult;
using roommate::admin::ServiceDoc;

int catalog_list(const DaemonConfig& cfg, bool as_json) {
  if (std::error_code ec; !std::filesystem::exists(cfg.catalog, ec)) {
    if (as_json) {
      json::print(CatalogDoc{});
    } else {
      std::fprintf(stderr, "no catalog at %s\n", cfg.catalog.c_str());
    }
    return roommate::app::exit_ok;
  }
  auto catalog = load_catalog(cfg.catalog);
  if (!catalog) {
    return as_json ? json::fail(catalog.error(), roommate::app::exit_config)
                   : (roommate::app::report(catalog.error()), roommate::app::exit_config);
  }
  const auto ranges = load_ranges(cfg.ranges).value_or(RangesFile{});
  CatalogDoc doc{catalog->version, {}};
  for (const auto& svc : catalog->services) {
    ServiceDoc d{svc.id, svc.name, svc.selected, svc.domains, svc.prefixes.size(),
                 !svc.asns.empty() || !svc.ranges_urls.empty(), 0, 0};
    if (auto r = ranges.find(svc.id); r != ranges.end()) {
      d.ranges = r->second.prefixes.size();
      d.updated = r->second.updated;
    }
    doc.services.push_back(std::move(d));
  }
  if (as_json) {
    json::print(doc);
    return roommate::app::exit_ok;
  }
  for (const auto& d : doc.services) {
    std::printf("%s\t%s\t%s\t%zu domains, %zu prefixes%s\n", d.id.c_str(), d.name.c_str(),
                d.fallback ? "default" : "optional", d.domains.size(), d.prefixes,
                d.downloads ? (", " + std::to_string(d.ranges) + " downloaded ranges").c_str() : "");
  }
  return roommate::app::exit_ok;
}

}

}

namespace roommated {

int catalog_command(const std::filesystem::path& config_path, int argc, char** argv) {
  using namespace catalog_docs;
  const bool as_json = json::take_flag(argc, argv);
  if (argc < 1 || (std::string_view(argv[0]) != "refresh" && std::string_view(argv[0]) != "list")) {
    return catalog_usage();
  }
  const bool list = std::string_view(argv[0]) == "list";
  bool accept = false;
  for (int i = 1; i < argc; ++i) {
    if (!list && std::string_view(argv[i]) == "--accept") {
      accept = true;
    } else {
      return catalog_usage();
    }
  }
  auto loaded = load_sources_config(config_path);
  if (!loaded) {
    if (as_json) {
      return json::fail(loaded.error(), roommate::app::exit_config);
    }
    roommate::app::report(loaded.error());
    return roommate::app::exit_config;
  }
  const DaemonConfig& cfg = *loaded;
  if (list) {
    return catalog_list(cfg, as_json);
  }
  RefreshDoc doc;
  if (std::error_code ec; !std::filesystem::exists(cfg.catalog, ec)) {
    if (as_json) {
      doc.applied = {ApplyState::applied, 0, "no catalog, nothing to refresh"};
      json::print(doc);
    } else {
      std::fprintf(stderr, "no catalog at %s, nothing to refresh\n", cfg.catalog.c_str());
    }
    return roommate::app::exit_ok;
  }
  auto loaded_catalog = load_catalog(cfg.catalog);
  if (!loaded_catalog) {
    if (as_json) {
      return json::fail(loaded_catalog.error(), roommate::app::exit_config);
    }
    roommate::app::report(loaded_catalog.error());
    return roommate::app::exit_config;
  }
  const CatalogFile& catalog = *loaded_catalog;
  RangesFile previous;
  if (auto r = load_ranges(cfg.ranges); r) {
    previous = std::move(*r);
  } else {
    std::fprintf(stderr, "warning: %s unreadable, starting over: %s\n", r.error().file.c_str(),
                 r.error().what.c_str());
  }
  RangesFile next;
  int problems = 0;
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  for (const auto& svc : catalog.services) {
    if (svc.asns.empty() && svc.ranges_urls.empty()) {
      continue;
    }
    std::vector<std::string> urls = svc.ranges_urls;
    for (auto asn : svc.asns) {
      urls.push_back(replace_all(cfg.ripe_url, "{asn}", std::to_string(asn)));
    }
    std::vector<roommate::core::Ipv4Prefix> fetched;
    bool failed = false;
    for (const auto& url : urls) {
      std::string error;
      auto body = https_get(url, cfg.sources_ca, error);
      if (!body) {
        std::fprintf(stderr, "warning: %s: %s: %s\n", svc.id.c_str(), url.c_str(), error.c_str());
        failed = true;
        break;
      }
      auto ps = extract_prefixes(*body);
      if (ps.empty()) {
        std::fprintf(stderr, "warning: %s: %s: no IPv4 ranges in the response\n", svc.id.c_str(), url.c_str());
        failed = true;
        break;
      }
      fetched.insert(fetched.end(), ps.begin(), ps.end());
    }
    const auto old = previous.find(svc.id);
    auto keep = [&](RefreshResult result, const char* why) {
      ++problems;
      std::size_t kept = 0;
      if (old != previous.end()) {
        next[svc.id] = old->second;
        kept = old->second.prefixes.size();
        std::fprintf(stderr, "warning: %s: %s, keeping the previous %zu ranges\n", svc.id.c_str(), why, kept);
      } else {
        std::fprintf(stderr, "warning: %s: %s, no previous ranges; only manual prefixes apply\n", svc.id.c_str(),
                     why);
      }
      doc.services.push_back({svc.id, result, kept});
    };
    if (failed) {
      keep(RefreshResult::failed, "fetch failed");
      continue;
    }
    auto ps = normalize(fetched);
    if (ps.size() > max_prefixes) {
      keep(RefreshResult::too_many, "too many ranges");
      continue;
    }
    if (old != previous.end() && !old->second.prefixes.empty() && !accept) {
      const double share = change_share(old->second.prefixes, ps);
      if (share > max_change) {
        std::fprintf(stderr, "warning: %s: ranges changed by %.0f%%\n", svc.id.c_str(), share * 100.0);
        keep(RefreshResult::held_back, "change held back (run 'roommated catalog refresh --accept' to take it)");
        continue;
      }
    }
    if (!as_json) {
      std::printf("%s: %zu ranges\n", svc.id.c_str(), ps.size());
    }
    doc.services.push_back({svc.id, RefreshResult::updated, ps.size()});
    next[svc.id] = RangesEntry{now, std::move(ps)};
  }
  {
    auto lock = lock_edits(cfg.ranges);
    if (!lock) {
      if (as_json) {
        return json::fail("", lock.error(), roommate::app::exit_runtime);
      }
      std::fprintf(stderr, "error: %s\n", lock.error().c_str());
      return roommate::app::exit_runtime;
    }
    if (!save_ranges(cfg.ranges, next)) {
      if (as_json) {
        return json::fail("", "cannot write " + cfg.ranges.string(), roommate::app::exit_runtime);
      }
      std::fprintf(stderr, "error: cannot write %s\n", cfg.ranges.c_str());
      return roommate::app::exit_runtime;
    }
  }
  const auto applied = apply_change(cfg.control, "catalog");
  if (as_json) {
    doc.applied = json::applied_doc(applied);
    json::print(doc);
  } else {
    std::fprintf(stderr, "ranges saved; %s\n", applied.text.c_str());
  }
  return problems == 0 && applied.ok ? roommate::app::exit_ok : roommate::app::exit_runtime;
}

}
