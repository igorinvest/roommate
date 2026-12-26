#include <gtest/gtest.h>

#include <unistd.h>

#include <filesystem>

#include "commands/catalog_edit.hpp"
#include "config/community_lists.hpp"
#include "config/ranges.hpp"
#include "fs.hpp"

using namespace roommated;
using roommate::core::Prefix;

namespace {

Prefix P(const char* s) { return *Prefix::parse(s); }

std::vector<std::string> strs(const std::vector<Prefix>& ps) {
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
  EXPECT_EQ(strs(extract_prefixes(json, false)), (std::vector<std::string>{"203.0.113.0/24", "198.51.100.0/24"}));
  EXPECT_EQ(strs(extract_prefixes("192.0.2.0/24\n192.0.2.0/33\n1.2.3/24\n192.0.2.0/24a", false)),
            std::vector<std::string>{"192.0.2.0/24"});
  EXPECT_TRUE(extract_prefixes("", true).empty());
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

TEST(CatalogAdd, KeepsTheFileAndSortsWhatWasTyped) {
  const std::string before = "# mine\nversion = \"1\"\n[[service]]\nid = \"chat\"\nname = \"Other\"  # note";
  const auto r = add_service(before, "c.toml", " Chat ",
                             "https://www.Chat.example/login?x=1, *.cdn.example.\nchat.example:443 AS64500 as64500 "
                             "203.0.113.9/24 192.0.2.7");
  ASSERT_TRUE(r) << r.error();
  EXPECT_TRUE(r->text.starts_with(before + "\n"));
  const auto back = parse_catalog(r->text, "c.toml");
  ASSERT_TRUE(back) << back.error().text();
  ASSERT_EQ(back->services.size(), 2u);
  const auto& s = back->services[1];
  EXPECT_EQ(s.id, "chat-2") << "an id in use is not given twice";
  EXPECT_EQ(s.name, "Chat");
  EXPECT_EQ(s.domains, (std::vector<std::string>{"chat.example", "cdn.example"}));
  EXPECT_EQ(s.asns, std::vector<std::uint32_t>{64500});
  EXPECT_EQ(strs(s.prefixes), (std::vector<std::string>{"203.0.113.0/24", "192.0.2.7/32"}));
}

TEST(CatalogAdd, RefusesWhatWouldNotWork) {
  const std::string file = "version = \"1\"\n[[service]]\nid = \"chat\"\nname = \"Chat\"\n";
  const auto refused = [&](std::string_view name, std::string_view addresses, std::string_view text) {
    return !add_service(text, "c.toml", name, addresses);
  };
  for (const auto* bad :
       {"", " , ", "com", "a b.example", "a.example/x b", "203.0.113.0/33", "300.1.2.3", "10.0.0.0/8", "0.0.0.0/0",
        "2001:db8::1", "AS0", "AS4294967296", "a_b.example", "a.example\"]", "user@a.example"}) {
    EXPECT_TRUE(refused("New", bad, file)) << bad;
  }
  EXPECT_TRUE(refused("chat", "a.example", file)) << "the same name twice";
  EXPECT_TRUE(refused(" ", "a.example", file));
  EXPECT_TRUE(refused("a\nb", "a.example", file));
  EXPECT_TRUE(refused("\xff", "a.example", file)) << "not UTF-8: the server could not read the file";
  EXPECT_TRUE(refused("New", "a.example", "version = ")) << "a broken file is not made longer";
  EXPECT_TRUE(refused("New", "a.example", "version = \"1\"\nservice = []\n"));
  EXPECT_FALSE(refused("Quote \" and \\", "a.example", file));
}

TEST(CommunityLists, OnlySitesOfThatListAreTaken) {
  const auto file = roommate::app::read_file(std::string(ROOMMATE_TEST_DATA) + "/community-lists.yml");
  ASSERT_TRUE(file);
  const auto sites = community_sites(*file, "music");
  ASSERT_TRUE(sites) << sites.error();
  EXPECT_EQ(*sites, (std::vector<std::string>{"music.test", "notmusic.test", "player.example"}));
  EXPECT_FALSE(community_sites(*file, "musi"));
  EXPECT_FALSE(community_sites(*file, "Music"));
  EXPECT_FALSE(community_sites(*file, "patterns")) << "a list without sites would empty the service";
  EXPECT_FALSE(community_sites("<html>\"music\"</html>", "music"));
  EXPECT_FALSE(community_sites("", "music"));
}

TEST(CommunityLists, LostSitesCountAndNewOnesDoNot) {
  EXPECT_DOUBLE_EQ(missing_share({}, {"a.test"}), 0.0);
  EXPECT_DOUBLE_EQ(missing_share({"a.test"}, {"a.test", "b.test", "c.test"}), 0.0);
  EXPECT_DOUBLE_EQ(missing_share({"a.test", "b.test"}, {"b.test"}), 0.5);
  EXPECT_DOUBLE_EQ(missing_share({"a.test"}, {}), 1.0);
}

TEST(CommunityLists, DownloadedSitesCountOnlyForTheListTheyCameFrom) {
  CatalogFile::Service svc;
  svc.domains = {"typed.test"};
  svc.list = "music";
  RangesEntry saved;
  saved.list = "music";
  EXPECT_EQ(sites_now(svc, nullptr), svc.domains);
  EXPECT_EQ(sites_now(svc, &saved), svc.domains) << "nothing downloaded must not empty the service";
  saved.domains = {"new.test"};
  EXPECT_EQ(sites_now(svc, &saved), saved.domains);
  svc.list = "video";
  EXPECT_EQ(sites_now(svc, &saved), svc.domains);
  svc.list = "";
  EXPECT_EQ(sites_now(svc, &saved), svc.domains);
}

TEST(CatalogAdd, RefusesABadListName) {
  for (const auto* bad : {"a b", "a\"", "A", "../x", "a\nb"}) {
    EXPECT_FALSE(add_service("version = \"1\"\n", "c.toml", "New", "a.example", bad)) << bad;
  }
}

TEST(CatalogRemove, LeavesEverythingElseAsItWas) {
  const std::string head = "# mine\nversion = \"1\"\n\n";
  const std::string one = "[[service]]\nid = \"one\"\nname = \"One\"  # [note]\n\n";
  const std::string two =
      "  [[service]]\nname = \"Two\"\nid = \"two\"\ndomains = [\"a.test\", # [[service]]\n  \"b.test\"]\n"
      "asn = [\n64500]\n\n";
  const std::string three = "# about three\n[[service]]\nid = \"three\"\ndefault = false\n";
  const auto all = head + one + two + three;
  const auto without = [&](const char* id) { return remove_service(all, "c.toml", id).value_or("refused"); };
  EXPECT_EQ(without("one"), head + two + three);
  EXPECT_EQ(without("two"), head + one + three);
  EXPECT_EQ(without("three"), head + one + two + "# about three\n");
  const auto last = remove_service("version = \"1\"\n[[service]]\nid = \"one\"", "c.toml", "one");
  EXPECT_EQ(last.value_or("refused"), "version = \"1\"\n");
}

TEST(CatalogRemove, RefusesWhatItCannotDoSafely) {
  EXPECT_FALSE(remove_service("version = \"1\"\n", "c.toml", "one"));
  EXPECT_FALSE(remove_service("version = \"1\"\n[[service]]\nid = \"one\"\nname = \"Two\"\n", "c.toml", "Two"));
  EXPECT_FALSE(remove_service("version = ", "c.toml", "one"));
  EXPECT_FALSE(remove_service("version = \"1\"\nservice = [{id = \"one\"}, {id = \"two\"}]\n", "c.toml", "one"));
}

TEST(RangesRefresh, Ipv6RangesOnlyWhenAskedForAndPublic) {
  const auto text = R"("2600:1::7/32" "2001:db8::/32" "::/0" "2000::/3" "fd00::/8" "::ffff:1.2.3.4/120" 12:30/5 x2600::/32
2600:2::/129 2600:3::/32z 198.51.100.0/24)";
  EXPECT_EQ(strs(extract_prefixes(text, false)), std::vector<std::string>{"198.51.100.0/24"});
  EXPECT_EQ(strs(extract_prefixes(text, true)), (std::vector<std::string>{"198.51.100.0/24", "2600:1::/32"}));
}

TEST(RangesRefresh, FirstIpv6RangesDoNotHideWhatHappensToIpv4) {
  const auto four = P("192.0.2.0/24");
  const auto six = P("2600:1::/32");
  EXPECT_DOUBLE_EQ(change_share({four}, {four, six}), 0.0) << "turning IPv6 on is no suspicious change";
  EXPECT_DOUBLE_EQ(change_share({four, six}, {six}), 1.0);
  EXPECT_DOUBLE_EQ(change_share({four, six}, {four}), 1.0);
}
