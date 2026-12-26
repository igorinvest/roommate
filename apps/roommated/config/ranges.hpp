#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config/config.hpp"
#include "core/base/net.hpp"

namespace roommated {

struct RangesEntry {
  std::int64_t updated = 0;
  std::vector<roommate::core::Prefix> prefixes = {};
  // The community list that `domains` came from, or empty.
  std::string list = {};
  std::vector<std::string> domains = {};
};

using RangesFile = std::map<std::string, RangesEntry>;

std::expected<RangesFile, AppError> load_ranges(const std::filesystem::path& path);
bool save_ranges(const std::filesystem::path& path, const RangesFile& in);

// The address ranges in a text of any format. IPv6 ones only if asked for, and only of the public internet.
std::vector<roommate::core::Prefix> extract_prefixes(std::string_view body, bool ipv6);
std::vector<roommate::core::Prefix> normalize(const std::vector<roommate::core::Prefix>& in);
// How much changed, as a part of what was there. The first ranges of a kind are no change.
double change_share(const std::vector<roommate::core::Prefix>& before,
                    const std::vector<roommate::core::Prefix>& after);

// The sites of a service: those of the community list it follows once they were downloaded, else the
// catalog's.
const std::vector<std::string>& sites_now(const CatalogFile::Service& svc, const RangesEntry* saved);

void merge_ranges(CatalogFile& catalog, const RangesFile& ranges);

}
