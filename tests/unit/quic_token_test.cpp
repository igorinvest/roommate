#include <gtest/gtest.h>

#include "core/base/crypto.hpp"
#include "server/fronts/quic_token.hpp"

using namespace roommate::core;
namespace quic_token = roommate::server::quic_token;

namespace {

quic_token::Key key() {
  quic_token::Key k{};
  k.fill(7);
  return k;
}

auth::SessionId sid() {
  auth::SessionId s{};
  for (std::size_t i = 0; i < s.size(); ++i) {
    s[i] = static_cast<std::uint8_t>(i);
  }
  return s;
}

}

TEST(QuicToken, RoundTrip) {
  quic_token::MemoryReplayCache cache;
  auto t = quic_token::mint(key(), 3, sid(), 1000);
  ASSERT_EQ(t.size(), quic_token::size);
  auto c = quic_token::verify(key(), t, 990, cache);
  ASSERT_TRUE(c);
  EXPECT_EQ(c->shard, 3);
  EXPECT_EQ(c->session, sid());
  EXPECT_EQ(c->expiry, 1000u);
}

TEST(QuicToken, Expired) {
  quic_token::MemoryReplayCache cache;
  auto t = quic_token::mint(key(), 0, sid(), 1000);
  EXPECT_EQ(quic_token::verify(key(), t, 1000, cache).has_value(), true);
  auto t2 = quic_token::mint(key(), 0, sid(), 1000);
  auto r = quic_token::verify(key(), t2, 1001, cache);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error(), Errc::expired);
}

TEST(QuicToken, SingleUse) {
  quic_token::MemoryReplayCache cache;
  auto t = quic_token::mint(key(), 0, sid(), 1000);
  ASSERT_TRUE(quic_token::verify(key(), t, 900, cache));
  auto r = quic_token::verify(key(), t, 901, cache);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error(), Errc::replayed);
}

TEST(QuicToken, TamperedAnyByte) {
  auto t = quic_token::mint(key(), 0, sid(), 1000);
  for (std::size_t i = 0; i < t.size(); ++i) {
    quic_token::MemoryReplayCache cache;
    auto bad = t;
    bad[i] ^= 0x01;
    auto r = quic_token::verify(key(), bad, 900, cache);
    ASSERT_FALSE(r) << i;
    EXPECT_EQ(r.error(), Errc::auth_failed) << i;
    EXPECT_EQ(cache.size(), 0u);
  }
}

TEST(QuicToken, WrongKeyAndLength) {
  quic_token::MemoryReplayCache cache;
  auto t = quic_token::mint(key(), 0, sid(), 1000);
  quic_token::Key other{};
  EXPECT_EQ(quic_token::verify(other, t, 900, cache).error(), Errc::auth_failed);
  t.pop_back();
  EXPECT_EQ(quic_token::verify(key(), t, 900, cache).error(), Errc::malformed);
  EXPECT_EQ(quic_token::verify(key(), {}, 900, cache).error(), Errc::malformed);
}

TEST(QuicToken, NoncesDiffer) {
  auto a = quic_token::mint(key(), 0, sid(), 1000);
  auto b = quic_token::mint(key(), 0, sid(), 1000);
  EXPECT_NE(a, b);
}

TEST(QuicToken, ReplayCachePurgesExpired) {
  quic_token::MemoryReplayCache cache;
  quic_token::Nonce n1{}, n2{};
  n2[0] = 1;
  EXPECT_TRUE(cache.insert(n1, 100, 50));
  EXPECT_FALSE(cache.insert(n1, 100, 60));
  EXPECT_TRUE(cache.insert(n2, 300, 200));
  EXPECT_EQ(cache.size(), 1u);
}
