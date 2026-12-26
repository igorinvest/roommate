#include <algorithm>

#include <gtest/gtest.h>

#include "server/policy/catalog_index.hpp"

using namespace roommate::core;
using roommate::server::Catalog;
using roommate::server::CatalogIndex;
using roommate::server::CatalogService;
using roommate::server::Selection;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }
Ipv4Prefix P(const char* s) { return *Ipv4Prefix::parse(s); }

Catalog sample() {
  Catalog c;
  c.version = "7";
  c.services.push_back({"video", "Video", {"Video.Example.", "cdn.video.example"}, {P("10.1.0.0/16")}, false, true});
  c.services.push_back({"chat", "Chat", {"chat.example"}, {P("10.2.0.0/16"), P("10.0.0.0/8")}, false, false});
  c.services.push_back({"big", "Big", {}, {P("20.0.0.0/8")}, true, false});
  return c;
}

}

TEST(CatalogIndex, WidePrefixesNeedReview) {
  const auto cat = sample();
  std::vector<std::string> rejected;
  const auto idx = CatalogIndex::build(&cat, &rejected);
  EXPECT_EQ(rejected, std::vector<std::string>{"chat"});
  EXPECT_EQ(idx.version(), "7");
  EXPECT_EQ(idx.defaults(), std::vector<std::string>{"video"});
  ASSERT_EQ(idx.wire().services.size(), 3u);
  EXPECT_EQ(idx.wire().services[1].prefixes, std::vector<std::string>{"10.2.0.0/16"});
  EXPECT_EQ(idx.wire().services[2].prefixes, std::vector<std::string>{"20.0.0.0/8"});
  Selection s;
  idx.choose(s, {"video"});
  EXPECT_TRUE(s.allowed.contains(A("10.1.4.1")));
  EXPECT_FALSE(s.allowed.contains(A("10.3.0.1")));
}

TEST(CatalogIndex, DigestFollowsTheContent) {
  const auto a = sample();
  auto b = sample();
  b.services[0].domains.push_back("more.example");
  const auto ia = CatalogIndex::build(&a);
  EXPECT_EQ(ia.sha256().size(), 64u);
  EXPECT_EQ(ia.sha256(), CatalogIndex::build(&a).sha256());
  EXPECT_NE(ia.sha256(), CatalogIndex::build(&b).sha256());
  const auto empty = CatalogIndex::build(nullptr);
  EXPECT_TRUE(empty.wire().services.empty());
  EXPECT_EQ(empty.sha256().size(), 64u);
}

TEST(CatalogIndex, ChoosingKeepsKnownServicesOnce) {
  const auto cat = sample();
  const auto idx = CatalogIndex::build(&cat);
  Selection s;
  idx.choose(s, {});
  EXPECT_TRUE(s.defaults);
  EXPECT_EQ(s.services, std::vector<std::string>{"video"});
  idx.choose(s, {"chat", "nope", "chat", "big"});
  EXPECT_FALSE(s.defaults);
  EXPECT_EQ(s.services, (std::vector<std::string>{"chat", "big"}));
  EXPECT_TRUE(s.allowed.contains(A("20.1.1.1")));
  EXPECT_FALSE(s.allowed.contains(A("10.1.1.1")));
  EXPECT_TRUE(CatalogIndex::selects(s, "big"));
  EXPECT_FALSE(CatalogIndex::selects(s, "video"));
}

TEST(CatalogIndex, NamesMatchTheLongestDomain) {
  auto cat = sample();
  cat.services[2].domains = {"video.example"};
  const auto idx = CatalogIndex::build(&cat);
  Selection s;
  idx.choose(s, {"video", "big"});
  ASSERT_NE(CatalogIndex::service_for(s, "www.cdn.video.example"), nullptr);
  EXPECT_EQ(*CatalogIndex::service_for(s, "www.cdn.video.example"), "video");
  ASSERT_NE(CatalogIndex::service_for(s, "video.example"), nullptr);
  EXPECT_EQ(CatalogIndex::service_for(s, "chat.example"), nullptr);
  EXPECT_EQ(CatalogIndex::service_for(s, "badvideo.example"), nullptr);
}

TEST(CatalogIndex, UpdateFollowsDefaultsAndDropsRemovedServices) {
  auto cat = sample();
  auto idx = CatalogIndex::build(&cat);
  Selection by_default;
  Selection picked;
  idx.choose(by_default, {});
  idx.choose(picked, {"chat", "big"});
  cat.services[0].selected = false;
  cat.services[2].selected = true;
  cat.services.erase(cat.services.begin() + 1);
  idx = CatalogIndex::build(&cat);
  idx.update(by_default);
  idx.update(picked);
  EXPECT_EQ(by_default.services, std::vector<std::string>{"big"});
  EXPECT_EQ(picked.services, std::vector<std::string>{"big"});
  EXPECT_FALSE(picked.allowed.contains(A("10.2.0.1")));
}

TEST(CatalogIndex, RoutesAddTheFakeRangeAndGateway) {
  const auto cat = sample();
  const auto idx = CatalogIndex::build(&cat);
  Selection s;
  idx.choose(s, {"video"});
  const auto routes = idx.routes(s, P("198.18.0.0/15"), A("10.66.0.1"), false);
  RangeSet back;
  for (const auto& r : routes) {
    back.add(r.start.v4().value, r.end.v4().value);
  }
  EXPECT_TRUE(back.contains(A("10.1.0.1")));
  EXPECT_TRUE(back.contains(A("198.19.255.1")));
  EXPECT_TRUE(back.contains(A("10.66.0.1")));
  EXPECT_FALSE(back.contains(A("10.66.0.2")));
}

TEST(CatalogIndex, Ipv6RangesStayOutUnlessIpv6IsOn) {
  auto cat = sample();
  cat.services[0].prefixes.emplace_back(*Ipv6Prefix::parse("2600:1::/32"));
  cat.services[0].prefixes.emplace_back(*Ipv6Prefix::parse("2600::/19"));
  const Ip site = *Ipv6::parse("2600:1::5");
  Selection s;
  const auto off = CatalogIndex::build(&cat);
  off.choose(s, {"video"});
  EXPECT_FALSE(s.allowed.contains(site));
  for (const auto& p : off.wire().services[0].prefixes) {
    EXPECT_EQ(p.find(':'), std::string::npos) << p;
  }

  std::vector<std::string> rejected;
  const auto on = CatalogIndex::build(&cat, &rejected, true);
  EXPECT_NE(std::ranges::find(rejected, "video"), rejected.end()) << "too wide without a review";
  on.choose(s, {"video"});
  EXPECT_TRUE(s.allowed.contains(site));
  EXPECT_FALSE(s.allowed.contains(*Ipv6::parse("2600:2::5")));
  // A client without IPv6 is given no IPv6 routes, whatever the server has.
  const auto six = [&](bool ipv6) {
    const auto routes = on.routes(s, P("198.18.0.0/15"), A("10.66.0.1"), ipv6);
    return std::ranges::count_if(routes, [](const auto& r) { return r.start.is_v6() || r.end.is_v6(); });
  };
  EXPECT_EQ(six(false), 0);
  EXPECT_GT(six(true), 0);
}
