#include <gtest/gtest.h>

#include "core/dns/dns.hpp"

using namespace roommate::core;
using namespace roommate::core::dns;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }

std::vector<std::uint8_t> upstream_answer(std::uint16_t id) {
  std::vector<std::uint8_t> m = {
      static_cast<std::uint8_t>(id >> 8),
      static_cast<std::uint8_t>(id),
      0x81,
      0x80,
      0,
      1,
      0,
      3,
      0,
      0,
      0,
      0,
      3,
      'W',
      'w',
      'W',
      4,
      's',
      'i',
      't',
      'e',
      4,
      't',
      'e',
      's',
      't',
      0,
      0,
      1,
      0,
      1,
      0xc0,
      0x0c,
      0,
      5,
      0,
      1,
      0,
      0,
      0,
      60,
      0,
      6,
      3,
      'c',
      'd',
      'n',
      0xc0,
      0x10,
      3,
      'c',
      'd',
      'n',
      0xc0,
      0x10,
      0,
      1,
      0,
      1,
      0,
      0,
      0x0e,
      0x10,
      0,
      4,
      203,
      0,
      113,
      10,
      0xc0,
      0x2b,
      0,
      1,
      0,
      1,
      0,
      0,
      0,
      30,
      0,
      4,
      203,
      0,
      113,
      11,
  };
  return m;
}

}

// Without the "recursion desired" flag real resolvers don't look a name up; the tests' own resolver ignores it.
TEST(Dns, QueryAsksForRecursion) {
  auto q = parse_query(build_query(0x1234, Question{"www.site.test", type_a, class_in}));
  ASSERT_TRUE(q);
  EXPECT_TRUE(q->rd);
}

TEST(Dns, QueryNameLowercased) {
  auto wire = build_query(1, Question{"WwW.Site.TEST", type_aaaa, class_in});
  auto q = parse_query(wire);
  ASSERT_TRUE(q);
  EXPECT_EQ(q->question.name, "www.site.test");
  EXPECT_EQ(q->question.type, type_aaaa);
}

TEST(Dns, QueryRejectsResponsesAndJunk) {
  auto wire = build_query(1, Question{"a.test", type_a, class_in});
  auto resp = wire;
  resp[2] |= 0x80;
  EXPECT_FALSE(parse_query(resp));
  auto two = wire;
  two[5] = 2;
  EXPECT_FALSE(parse_query(two));
  EXPECT_FALSE(parse_query(std::span(wire).first(11)));
  EXPECT_FALSE(parse_query(std::span(wire).first(wire.size() - 1)));
  std::vector<std::uint8_t> dotted = {0, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 3, 'a', '.', 'b', 0, 0, 1, 0, 1};
  EXPECT_FALSE(parse_query(dotted));
  std::vector<std::uint8_t> loop = {0, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0xc0, 12, 0, 1, 0, 1};
  EXPECT_FALSE(parse_query(loop));
}

TEST(Dns, AnswerFollowsCompressionAndKeepsOnlyA) {
  auto a = parse_answer(upstream_answer(0xbeef));
  ASSERT_TRUE(a);
  EXPECT_EQ(a->id, 0xbeef);
  EXPECT_EQ(a->rcode, Rcode::noerror);
  EXPECT_EQ(a->question.name, "www.site.test");
  ASSERT_EQ(a->records.size(), 2u);
  EXPECT_EQ(a->records[0].addr, A("203.0.113.10"));
  EXPECT_EQ(a->records[0].ttl, 3600u);
  EXPECT_EQ(a->records[1].addr, A("203.0.113.11"));
  EXPECT_EQ(a->records[1].ttl, 30u);
}

TEST(Dns, AnswerTruncatedIsRejected) {
  auto m = upstream_answer(1);
  for (std::size_t n = 12; n < m.size(); ++n) {
    auto a = parse_answer(std::span(m).first(n));
    EXPECT_FALSE(a && a->records.size() == 2) << n;
  }
}

TEST(Dns, NameIn) {
  EXPECT_TRUE(name_in("site.test", "site.test"));
  EXPECT_TRUE(name_in("a.b.site.test", "site.test"));
  EXPECT_FALSE(name_in("badsite.test", "site.test"));
  EXPECT_FALSE(name_in("site.test.evil", "site.test"));
  EXPECT_FALSE(name_in("test", "site.test"));
  EXPECT_FALSE(name_in("site.test", ""));
}

// "No such name", kept for a day by the zone (SOA), and an OPT record, whose "TTL" is flags.
TEST(Dns, LimitTtlReachesEveryRecordButOpt) {
  auto m = build_answer(Query{7, true, {"a.test", type_a, class_in}}, Rcode::nxdomain, {});
  m[9] = 1;   // authority
  m[11] = 1;  // additional
  const std::size_t soa = m.size() + 6;
  m.insert(m.end(), {0xc0, 0x0c, 0, 6, 0, 1, 0, 1, 0x51, 0x80, 0, 2, 0, 0});
  const std::size_t opt = m.size() + 5;
  m.insert(m.end(), {0, 0, 41, 4, 0xd0, 0x80, 0, 0x80, 0, 0, 0});
  auto limited = m;
  limit_ttl(limited, 30);
  auto expected = m;
  expected[soa] = expected[soa + 1] = expected[soa + 2] = 0;
  expected[soa + 3] = 30;
  EXPECT_EQ(limited, expected);
  EXPECT_EQ(limited[opt], 0x80);
  limit_ttl(limited, 300);  // never longer
  EXPECT_EQ(limited, expected);
  // Cut anywhere: nothing outside the message is touched.
  for (std::size_t n = 0; n < m.size(); ++n) {
    std::vector<std::uint8_t> cut(m.begin(), m.begin() + static_cast<std::ptrdiff_t>(n));
    limit_ttl(cut, 30);
    EXPECT_EQ(cut.size(), n);
  }
}
