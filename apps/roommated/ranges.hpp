#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config.hpp"
#include "core/base/net.hpp"

namespace roommated {

struct RangesEntry {
  std::int64_t updated = 0;
  std::vector<roommate::core::Ipv4Prefix> prefixes;
};

using RangesFile = std::map<std::string, RangesEntry>;

std::expected<RangesFile, AppError> load_ranges(const std::filesystem::path& path);
bool save_ranges(const std::filesystem::path& path, const RangesFile& in);

std::vector<roommate::core::Ipv4Prefix> extract_prefixes(std::string_view body);
std::vector<roommate::core::Ipv4Prefix> normalize(const std::vector<roommate::core::Ipv4Prefix>& in);
double change_share(const std::vector<roommate::core::Ipv4Prefix>& before,
                    const std::vector<roommate::core::Ipv4Prefix>& after);

void merge_ranges(CatalogFile& catalog, const RangesFile& ranges);

int catalog_command(const std::filesystem::path& config_path, int argc, char** argv);

}
