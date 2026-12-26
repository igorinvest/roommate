#include "commands/catalog_refresh.hpp"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "commands/catalog_edit.hpp"
#include "commands/https_get.hpp"
#include "commands/json_out.hpp"
#include "config/community_lists.hpp"
#include "config/edit_lock.hpp"
#include "config/ranges.hpp"
#include "exit_codes.hpp"
#include "service/control.hpp"

namespace roommated {

namespace {

using roommate::admin::ApplyState;
using roommate::admin::RefreshDoc;
using roommate::admin::RefreshResult;
using roommate::core::Prefix;

constexpr double max_change = 0.5;
constexpr const char* held_back = "change held back (run 'roommated catalog refresh --accept' to take it)";

std::string replace_all(std::string s, std::string_view from, const std::string& to) {
  for (auto p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size())) {
    s.replace(p, from.size(), to);
  }
  return s;
}

void warn(const std::string& id, const std::string& text) {
  std::fprintf(stderr, "warning: %s: %s\n", id.c_str(), text.c_str());
}

class Refresh {
public:
  Refresh(const DaemonConfig& cfg, const CatalogFile& catalog, const RangesFile& previous, bool accept)
      : cfg_(cfg), catalog_(catalog), saved_(previous), accept_(accept) {}

  // Puts what the service has now into `entry`, which holds what it had before.
  RefreshResult ranges(const CatalogFile::Service& svc, RangesEntry& entry) {
    if (!cfg_.server.ipv6) {
      std::erase_if(entry.prefixes, [](const Prefix& p) { return p.addr.is_v6(); });
    }
    const auto keep = [&](RefreshResult result, const std::string& why) {
      warn(svc.id, why + (entry.prefixes.empty()
                              ? ", no previous ranges; only manual prefixes apply"
                              : ", keeping the previous " + std::to_string(entry.prefixes.size()) + " ranges"));
      return result;
    };
    const auto fetched = download_ranges(svc);
    if (!fetched) {
      return keep(RefreshResult::failed, "fetch failed");
    }
    auto now = normalize(*fetched);
    if (now.size() > entry.prefixes.size() && !fits(svc.id, {0, now, entry.list, entry.domains})) {
      return keep(RefreshResult::too_many, "with its new ranges the list of services would be too long for clients");
    }
    if (!entry.prefixes.empty() && !accept_) {
      if (const double share = change_share(entry.prefixes, now); share > max_change) {
        warn(svc.id, "ranges changed by " + std::to_string(static_cast<int>(share * 100.0)) + "%");
        return keep(RefreshResult::held_back, held_back);
      }
    }
    entry.prefixes = std::move(now);
    return RefreshResult::updated;
  }

  RefreshResult sites(const CatalogFile::Service& svc, RangesEntry& entry) {
    const bool followed = entry.list == svc.list && !entry.domains.empty();
    const auto before = followed ? entry.domains : svc.domains;
    const auto keep = [&](RefreshResult result, const std::string& why) {
      warn(svc.id, why + ", keeping the previous " + std::to_string(before.size()) + " sites");
      if (!followed) {
        entry.list.clear();
        entry.domains.clear();
      }
      return result;
    };
    const auto* file = community_file();
    if (file == nullptr) {
      return keep(RefreshResult::failed, "fetch failed");
    }
    auto now = community_sites(*file, svc.list);
    if (!now) {
      return keep(RefreshResult::failed, now.error());
    }
    if (!accept_ && missing_share(before, *now) > max_change) {
      return keep(RefreshResult::held_back, held_back);
    }
    if (now->size() > before.size() && !fits(svc.id, {0, entry.prefixes, svc.list, *now})) {
      return keep(RefreshResult::too_many, "with its new sites the list of services would be too long for clients");
    }
    entry.list = svc.list;
    entry.domains = std::move(*now);
    return RefreshResult::updated;
  }

  // What the size of the catalog is judged with, for the services after this one.
  void save(const std::string& id, const RangesEntry& entry) { saved_[id] = entry; }

private:
  // Whether clients would take the whole catalog with this entry in it.
  bool fits(const std::string& id, RangesEntry entry) const {
    auto trial = saved_;
    trial[id] = std::move(entry);
    return client_size(catalog_, trial) <= max_client_size;
  }

  std::optional<std::vector<Prefix>> download_ranges(const CatalogFile::Service& svc) {
    std::vector<std::string> urls = svc.ranges_urls;
    for (auto asn : svc.asns) {
      urls.push_back(replace_all(cfg_.ripe_url, "{asn}", std::to_string(asn)));
    }
    std::vector<Prefix> out;
    for (const auto& url : urls) {
      std::string error;
      const auto body = https_get(url, cfg_.sources_ca, error);
      if (!body) {
        warn(svc.id, url + ": " + error);
        return std::nullopt;
      }
      const auto ps = extract_prefixes(*body, cfg_.server.ipv6);
      if (ps.empty()) {
        warn(svc.id, url + ": no address ranges in the response");
        return std::nullopt;
      }
      out.insert(out.end(), ps.begin(), ps.end());
    }
    return out;
  }

  // One file has every list: it is downloaded once, and its host does not learn which lists are used.
  const std::string* community_file() {
    if (!asked_) {
      asked_ = true;
      std::string error;
      file_ = https_get(cfg_.lists_url, cfg_.sources_ca, error);
      if (!file_) {
        std::fprintf(stderr, "warning: %s: %s\n", cfg_.lists_url.c_str(), error.c_str());
      }
    }
    return file_ ? &*file_ : nullptr;
  }

  const DaemonConfig& cfg_;
  const CatalogFile& catalog_;
  RangesFile saved_;
  bool accept_;
  bool asked_ = false;
  std::optional<std::string> file_;
};

}

int catalog_refresh_command(const DaemonConfig& cfg, bool accept, bool as_json) {
  const auto fail = [&](const std::string& message) {
    if (as_json) {
      return json::fail("", message, roommate::app::exit_runtime);
    }
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return roommate::app::exit_runtime;
  };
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
  const auto catalog = load_catalog(cfg.catalog);
  if (!catalog) {
    if (as_json) {
      return json::fail(catalog.error(), roommate::app::exit_config);
    }
    roommate::app::report(catalog.error());
    return roommate::app::exit_config;
  }
  RangesFile previous;
  if (auto r = load_ranges(cfg.ranges); r) {
    previous = std::move(*r);
  } else {
    std::fprintf(stderr, "warning: %s unreadable, starting over: %s\n", r.error().file.c_str(), r.error().what.c_str());
  }
  Refresh refresh(cfg, *catalog, previous, accept);
  RangesFile next;
  bool problems = false;
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  for (const auto& svc : catalog->services) {
    const bool has_ranges = !svc.asns.empty() || !svc.ranges_urls.empty();
    if (!has_ranges && svc.list.empty()) {
      continue;
    }
    const auto old = previous.find(svc.id);
    RangesEntry entry = old != previous.end() ? old->second : RangesEntry{};
    auto result = RefreshResult::updated;
    if (has_ranges) {
      result = refresh.ranges(svc, entry);
    } else {
      entry.prefixes.clear();
    }
    if (!svc.list.empty()) {
      const auto sites = refresh.sites(svc, entry);
      result = result == RefreshResult::updated ? sites : result;
    } else {
      entry.list.clear();
      entry.domains.clear();
    }
    if (result == RefreshResult::updated) {
      entry.updated = now;
      if (!as_json) {
        std::printf("%s: %zu ranges%s\n", svc.id.c_str(), entry.prefixes.size(),
                    svc.list.empty() ? "" : (", " + std::to_string(entry.domains.size()) + " sites").c_str());
      }
    }
    problems = problems || result != RefreshResult::updated;
    doc.services.push_back({svc.id, result, entry.prefixes.size()});
    if (!entry.prefixes.empty() || !entry.domains.empty() || result == RefreshResult::updated) {
      refresh.save(svc.id, entry);
      next[svc.id] = std::move(entry);
    }
  }
  {
    const auto lock = lock_edits(cfg.ranges);
    if (!lock) {
      return fail(lock.error());
    }
    if (!save_ranges(cfg.ranges, next)) {
      return fail("cannot write " + cfg.ranges.string());
    }
  }
  const auto applied = apply_change(cfg.control, "catalog");
  if (as_json) {
    doc.applied = json::applied_doc(applied);
    json::print(doc);
  } else {
    std::fprintf(stderr, "ranges saved; %s\n", applied.text.c_str());
  }
  return !problems && applied.ok ? roommate::app::exit_ok : roommate::app::exit_runtime;
}

}
