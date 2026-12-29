#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>

#include "machine/site_finder.hpp"

using namespace roommated;
using roommate::core::Ipv4;
using roommate::core::Ipv4Prefix;

namespace {

Ipv4 ip(const char* text) { return *Ipv4::parse(text); }
Ipv4Prefix net(const char* text) { return *Ipv4Prefix::parse(text); }

// Neighbours with one certificate each. Names in `elsewhere` point to another address too.
struct Street {
  std::map<std::uint32_t, std::vector<std::string>> certificates;
  std::set<std::string> elsewhere;
  std::set<std::string> unfit;
  std::set<std::string> moved;
  std::vector<Ipv4> asked;
  int waits = 0;
  int checks = 0;

  void add(const char* at, std::vector<std::string> names) { certificates[ip(at).value] = std::move(names); }

  std::vector<std::string> search(const char* area = "198.51.100.10/24") {
    const auto at = [this](const std::string& name) {
      std::vector<Ipv4> out;
      for (const auto& [a, names] : certificates) {
        if (std::find(names.begin(), names.end(), name) != names.end()) {
          out.push_back(Ipv4{a});
        }
      }
      if (elsewhere.contains(name)) {
        out = {ip("192.0.2.1")};
      }
      return out;
    };
    return find_sites(net(area), ip("198.51.100.10"),
                      {.host_name = [](Ipv4 a) { return a == ip("198.51.100.10") ? "vm1.provider.test" : ""; },
                       .certificate_names =
                           [this](Ipv4 a) {
                             asked.push_back(a);
                             const auto it = certificates.find(a.value);
                             return it == certificates.end() ? std::vector<std::string>{} : it->second;
                           },
                       .addresses = at,
                       .check =
                           [this](const std::string& name) {
                             ++checks;
                             CoverVerdict v;
                             v.reached = true;
                             v.warnings = unfit.contains(name) ? 1 : 0;
                             return v;
                           },
                       .front_page = [this](const std::string& name) { return !moved.contains(name); },
                       .wait = [this] { ++waits; },
                       .say = [](const std::string&) {}});
  }
};

}

TEST(SiteFinder, TakesOnlySitesThatLiveNextDoorAndSuit) {
  Street s;
  s.add("198.51.100.20", {"good.test"});
  s.add("198.51.100.21", {"cdn-customer.test"});
  s.add("198.51.100.22", {"old-tls.test"});
  s.add("198.51.100.23", {"moved.test"});
  s.add("198.51.100.24", {"*.wild.test"});
  s.add("198.51.100.25", {"mail.shop.test"});
  s.add("198.51.100.26", {"panel7.provider.test"});
  s.elsewhere = {"cdn-customer.test"};
  s.unfit = {"old-tls.test"};
  s.moved = {"moved.test"};
  EXPECT_EQ(s.search(), std::vector<std::string>{"good.test"});
}

TEST(SiteFinder, NeverLeavesTheNeighbourhoodOrAsksTwice) {
  Street s;
  EXPECT_TRUE(s.search("198.51.100.10/8").empty());
  std::set<std::uint32_t> once;
  for (const auto a : s.asked) {
    EXPECT_TRUE(net("198.51.100.0/24").contains(a)) << a.str();
    EXPECT_NE(a, ip("198.51.100.10"));
    EXPECT_TRUE(once.insert(a.value).second) << a.str();
  }
  EXPECT_EQ(s.asked.size(), 253u);
  EXPECT_EQ(s.waits, 252);
}

TEST(SiteFinder, StopsWhenItHasEnough) {
  Street s;
  for (int i = 20; i < 250; ++i) {
    s.add(("198.51.100." + std::to_string(i)).c_str(), {"site" + std::to_string(i) + ".test"});
  }
  EXPECT_EQ(s.search().size(), enough_sites);
  EXPECT_LT(s.asked.size(), 40u);
}

TEST(SiteFinder, OneSiteIsCheckedForEachAddress) {
  Street s;
  s.add("198.51.100.20", {"a.test", "b.test", "c.test"});
  s.unfit = {"a.test", "b.test", "c.test"};
  EXPECT_TRUE(s.search().empty());
  EXPECT_EQ(s.checks, 1);
}

TEST(SiteFinder, SharedFrontsAreNotAsked) {
  Street s;
  s.add("104.16.5.9", {"customer.test"});
  EXPECT_TRUE(s.search("104.16.5.1/24").empty());
  EXPECT_TRUE(s.asked.empty());
}

TEST(SiteFinder, NamesThatAreNotWebsites) {
  const auto at = ip("203.0.113.7");
  for (const char* name : {"203-0-113-7.host.test", "ip7.113.0.203.host.test", "home.duckdns.org", "vpn.a.test",
                           "*.a.test", "203.0.113.7", "localhost", "vm9.provider.test", "provider.test"}) {
    EXPECT_FALSE(like_a_website(name, at, "vm1.provider.test")) << name;
  }
  for (const char* name : {"a.test", "www.a.test", "web7.test", "notprovider.test"}) {
    EXPECT_TRUE(like_a_website(name, at, "vm1.provider.test")) << name;
  }
}

TEST(SiteFinder, FrontPageThatLeadsElsewhere) {
  const auto to = [](const char* where) {
    return std::string("HTTP/1.1 301 Moved\r\nLocation: ") + where + "\r\n\r\n";
  };
  EXPECT_TRUE(stays_on_site("HTTP/1.1 200 OK\r\n\r\n", "a.test"));
  EXPECT_TRUE(stays_on_site(to("https://www.a.test/en"), "a.test"));
  EXPECT_TRUE(stays_on_site(to("/en"), "a.test"));
  for (const char* where : {"https://b.test/", "http://a.test/", "//b.test/", "https://a.test.b.test/", ""}) {
    EXPECT_FALSE(stays_on_site(to(where), "a.test")) << where;
  }
  for (const char* head : {"HTTP/1.1 403 Forbidden\r\n\r\n", "HTTP/1.1 301 Moved\r\n\r\n", "HTTP/1.1", ""}) {
    EXPECT_FALSE(stays_on_site(head, "a.test")) << head;
  }
}
