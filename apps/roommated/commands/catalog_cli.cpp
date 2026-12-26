#include "commands/catalog_cli.hpp"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "commands/catalog_edit.hpp"
#include "commands/https_get.hpp"
#include "commands/json_out.hpp"
#include "config/config.hpp"
#include "config/edit_lock.hpp"
#include "config/ranges.hpp"
#include "exit_codes.hpp"
#include "service/control.hpp"

namespace roommated {

namespace {

constexpr std::size_t max_prefixes = 4096;
constexpr double max_change = 0.5;

std::string replace_all(std::string s, std::string_view from, const std::string& to) {
  for (auto p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size())) {
    s.replace(p, from.size(), to);
  }
  return s;
}

}

namespace catalog_docs {

int catalog_usage() {
  std::fprintf(stderr,
               "usage: roommated [-c CONFIG] catalog list\n"
               "       roommated [-c CONFIG] catalog add NAME ADDRESS...\n"
               "       roommated [-c CONFIG] catalog refresh [--accept]\n"
               "Each takes --json: one JSON object on stdout, for programs.\n");
  return roommate::app::exit_usage;
}

using roommate::admin::ApplyState;
using roommate::admin::CatalogDoc;
using roommate::admin::RefreshDoc;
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
    ServiceDoc d{
        svc.id, svc.name, svc.selected, svc.domains, svc.prefixes.size(), !svc.asns.empty() || !svc.ranges_urls.empty(),
        0,      0};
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

int catalog_command(const std::filesystem::path& config_path, int argc, char** argv) {
  using namespace catalog_docs;
  const bool as_json = json::take_flag(argc, argv);
  if (argc >= 3 && std::string_view(argv[0]) == "add") {
    std::string addresses;
    for (int i = 2; i < argc; ++i) {
      addresses += std::string(argv[i]) + " ";
    }
    return catalog_add_command(config_path, argv[1], addresses, as_json);
  }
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
    std::fprintf(stderr, "warning: %s unreadable, starting over: %s\n", r.error().file.c_str(), r.error().what.c_str());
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
        std::fprintf(stderr, "warning: %s: %s, no previous ranges; only manual prefixes apply\n", svc.id.c_str(), why);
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
