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
  std::vector<roommate::core::Ipv4Prefix> prefixes = {};
  // The community list that `domains` came from, or empty.
  std::string list = {};
  std::vector<std::string> domains = {};
};

using RangesFile = std::map<std::string, RangesEntry>;

std::expected<RangesFile, AppError> load_ranges(const std::filesystem::path& path);
bool save_ranges(const std::filesystem::path& path, const RangesFile& in);

std::vector<roommate::core::Ipv4Prefix> extract_prefixes(std::string_view body);
std::vector<roommate::core::Ipv4Prefix> normalize(const std::vector<roommate::core::Ipv4Prefix>& in);
double change_share(const std::vector<roommate::core::Ipv4Prefix>& before,
                    const std::vector<roommate::core::Ipv4Prefix>& after);

// The sites of a service: those of the community list it follows once they were downloaded, else the
// catalog's.
const std::vector<std::string>& sites_now(const CatalogFile::Service& svc, const RangesEntry* saved);

void merge_ranges(CatalogFile& catalog, const RangesFile& ranges);

}
