#include <gtest/gtest.h>

#include <unistd.h>

#include <filesystem>

#include "ranges.hpp"

using namespace roommated;
using roommate::core::Ipv4Prefix;

namespace {

Ipv4Prefix P(const char* s) { return *Ipv4Prefix::parse(s); }

std::vector<std::string> strs(const std::vector<Ipv4Prefix>& ps) {
  std::vector<std::string> out;
  for (const auto& p : ps) {
    out.push_back(p.str());
  }
  return out;
}

}

TEST(RangesRefresh, ExtractFindsPrefixesInAnyText) {
  const auto json = R"({"data":{"prefixes":[{"prefix":"203.0.113.0/24"},{"prefix":"2001:db8::/32"},)"
                    R"({"prefix":"198.51.100.7/24"},{"prefix":"10.0.0.0/7"}],"note":"v1.2.3.4/8 x9.9.9.9/16"}})";
  EXPECT_EQ(strs(extract_prefixes(json)), (std::vector<std::string>{"203.0.113.0/24", "198.51.100.0/24"}));
  EXPECT_EQ(strs(extract_prefixes("192.0.2.0/24\n192.0.2.0/33\n1.2.3/24\n192.0.2.0/24a")),
            std::vector<std::string>{"192.0.2.0/24"});
  EXPECT_TRUE(extract_prefixes("").empty());
}

TEST(RangesRefresh, NormalizeMergesAndSplitsWidePrefixes) {
  EXPECT_EQ(strs(normalize({P("203.0.113.0/25"), P("203.0.113.128/25"), P("203.0.113.0/24")})),
            std::vector<std::string>{"203.0.113.0/24"});
  const auto wide = normalize({P("10.0.0.0/15")});
  EXPECT_EQ(strs(wide), (std::vector<std::string>{"10.0.0.0/16", "10.1.0.0/16"}));
  EXPECT_TRUE(normalize({}).empty());
}

TEST(RangesRefresh, ChangeShareMeasuresAgainstTheOldList) {
  EXPECT_DOUBLE_EQ(change_share({}, {}), 0.0);
  EXPECT_DOUBLE_EQ(change_share({}, {P("192.0.2.0/24")}), 1.0);
  EXPECT_DOUBLE_EQ(change_share({P("192.0.2.0/24")}, {P("192.0.2.0/24")}), 0.0);
  EXPECT_DOUBLE_EQ(change_share({P("192.0.2.0/24")}, {P("192.0.2.0/25")}), 0.5);
  EXPECT_DOUBLE_EQ(change_share({P("192.0.2.0/24")}, {P("198.51.100.0/24")}), 2.0);
}

TEST(RangesRefresh, MergeAddsOnlyToServicesWithSources) {
  CatalogFile cat;
  cat.version = "1";
  CatalogFile::Service net;
  net.id = "net";
  net.prefixes = {P("192.0.2.0/24")};
  net.asns = {64500};
  CatalogFile::Service fixed;
  fixed.id = "fixed";
  fixed.prefixes = {P("198.51.100.0/24")};
  cat.services = {net, fixed};
  RangesFile ranges;
  ranges["net"] = RangesEntry{1, {P("203.0.113.0/24")}};
  ranges["fixed"] = RangesEntry{1, {P("203.0.113.0/24")}};
  merge_ranges(cat, ranges);
  EXPECT_EQ(strs(cat.services[0].prefixes), (std::vector<std::string>{"192.0.2.0/24", "203.0.113.0/24"}));
  EXPECT_EQ(strs(cat.services[1].prefixes), std::vector<std::string>{"198.51.100.0/24"});
}

TEST(RangesRefresh, SavedRangesLoadBack) {
  const auto dir = std::filesystem::temp_directory_path() / ("roommate-ranges-" + std::to_string(::getpid()));
  const auto file = dir / "sub" / "ranges.toml";
  EXPECT_TRUE(load_ranges(file) && load_ranges(file)->empty());
  RangesFile in;
  in["video"] = RangesEntry{1700000000, {P("203.0.113.0/24"), P("198.51.100.0/24")}};
  in["chat"] = RangesEntry{5, {}};
  ASSERT_TRUE(save_ranges(file, in));
  auto back = load_ranges(file);
  ASSERT_TRUE(back) << back.error().text();
  ASSERT_EQ(back->size(), 2u);
  EXPECT_EQ(back->at("video").updated, 1700000000);
  EXPECT_EQ(strs(back->at("video").prefixes), strs(in["video"].prefixes));
  EXPECT_TRUE(back->at("chat").prefixes.empty());
  std::filesystem::remove_all(dir);
}
