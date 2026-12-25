#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <vector>

#include <openssl/bio.h>
#include <openssl/ssl.h>

#include "core/reality/fingerprint.hpp"

#ifndef ROOMMATE_TEST_DATA
#define ROOMMATE_TEST_DATA "."
#endif

namespace {

using roommate::core::fingerprint::HelloProfile;
using Bytes = std::vector<std::uint8_t>;

bool grease(std::uint16_t v) { return (v & 0x0f0f) == 0x0a0a && (v >> 8) == (v & 0xff); }

std::uint16_t u16(const Bytes& b, std::size_t i) { return static_cast<std::uint16_t>((b[i] << 8) | b[i + 1]); }

std::vector<std::uint16_t> list16(const Bytes& b, std::size_t from, std::size_t len) {
  std::vector<std::uint16_t> out;
  for (std::size_t i = from; i + 1 < from + len; i += 2) {
    const auto v = u16(b, i);
    out.push_back(grease(v) ? 0x0a0a : v);
  }
  return out;
}

struct Hello {
  std::uint16_t record_version = 0;
  std::size_t session_id = 0;
  std::vector<std::uint16_t> ciphers;
  std::vector<std::uint16_t> extensions;
  std::map<std::uint16_t, Bytes> values;
};

Hello dissect(const Bytes& d) {
  Hello h;
  h.record_version = u16(d, 1);
  Bytes body(d.begin() + 9, d.end());
  std::size_t i = 2 + 32;
  h.session_id = body[i];
  i += 1 + body[i];
  const auto cl = u16(body, i);
  h.ciphers = list16(body, i + 2, cl);
  i += 2 + cl;
  i += 1 + body[i];
  const std::size_t end = i + 2 + u16(body, i);
  i += 2;
  while (i < end) {
    auto t = u16(body, i);
    const auto l = u16(body, i + 2);
    if (grease(t)) {
      t = 0x0a0a;
    }
    h.extensions.push_back(t);
    h.values[t] = Bytes(body.begin() + static_cast<std::ptrdiff_t>(i + 4),
                        body.begin() + static_cast<std::ptrdiff_t>(i + 4 + l));
    i += 4 + l;
  }
  return h;
}

std::vector<std::uint16_t> u16_body(const Bytes& v, std::size_t skip) { return list16(v, skip, v.size() - skip); }

std::vector<std::pair<std::uint16_t, std::size_t>> key_shares(const Bytes& v) {
  std::vector<std::pair<std::uint16_t, std::size_t>> out;
  for (std::size_t j = 2; j + 4 <= v.size();) {
    auto g = u16(v, j);
    const auto l = u16(v, j + 2);
    out.emplace_back(grease(g) ? 0x0a0a : g, l);
    j += 4 + l;
  }
  return out;
}

Bytes ours(HelloProfile profile) {
  bssl::UniquePtr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()));
  EXPECT_TRUE(roommate::core::fingerprint::configure_ctx(ctx.get(), profile));
  bssl::UniquePtr<SSL> ssl(SSL_new(ctx.get()));
  EXPECT_TRUE(roommate::core::fingerprint::configure_ssl(ssl.get(), profile));
  SSL_set_tlsext_host_name(ssl.get(), "www.cover.test");
  BIO* in = BIO_new(BIO_s_mem());
  BIO* out = BIO_new(BIO_s_mem());
  SSL_set_bio(ssl.get(), in, out);
  SSL_set_connect_state(ssl.get());
  SSL_do_handshake(ssl.get());
  const std::uint8_t* p = nullptr;
  std::size_t n = 0;
  BIO_mem_contents(out, &p, &n);
  return Bytes(p, p + n);
}

Bytes recorded(const char* name) {
  std::ifstream f(std::string(ROOMMATE_TEST_DATA) + "/" + name, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(f), {});
}

void same_as_chrome(const char* recording, HelloProfile profile) {
  const auto c = recorded(recording);
  ASSERT_GT(c.size(), 100u);
  const auto mine = ours(profile);
  if (const char* dump = std::getenv("ROOMMATE_DUMP_HELLO")) {
    std::ofstream(dump, std::ios::binary).write(reinterpret_cast<const char*>(mine.data()),
                                                 static_cast<std::streamsize>(mine.size()));
  }
  auto a = dissect(c);
  auto b = dissect(mine);
  EXPECT_EQ(a.record_version, b.record_version);
  EXPECT_EQ(a.session_id, b.session_id);
  EXPECT_EQ(a.ciphers, b.ciphers);
  auto sa = a.extensions, sb = b.extensions;
  std::sort(sa.begin(), sa.end());
  std::sort(sb.begin(), sb.end());
  EXPECT_EQ(sa, sb);
  EXPECT_EQ(a.extensions.front(), 0x0a0a);
  EXPECT_EQ(b.extensions.front(), 0x0a0a);
  EXPECT_EQ(a.extensions.back(), b.extensions.back());
  for (std::uint16_t t : {std::uint16_t{10}, std::uint16_t{13}}) {
    EXPECT_EQ(u16_body(a.values[t], 2), u16_body(b.values[t], 2)) << t;
  }
  EXPECT_EQ(u16_body(a.values[43], 1), u16_body(b.values[43], 1));
  EXPECT_EQ(u16_body(a.values[27], 1), u16_body(b.values[27], 1));
  EXPECT_EQ(key_shares(a.values[51]), key_shares(b.values[51]));
  for (std::uint16_t t : {std::uint16_t{5}, std::uint16_t{11}, std::uint16_t{16}, std::uint16_t{18},
                          std::uint16_t{23}, std::uint16_t{35}, std::uint16_t{45}, std::uint16_t{17613},
                          std::uint16_t{51764}, std::uint16_t{65281}}) {
    EXPECT_EQ(a.values[t], b.values[t]) << t;
  }
  ASSERT_TRUE(b.values.contains(65037));
  EXPECT_GT(b.values[65037].size(), 100u);
  EXPECT_FALSE(b.values.contains(21));
}

TEST(Fingerprint, MatchesChrome159) { same_as_chrome("chrome-159-hello.bin", HelloProfile::chrome); }

TEST(Fingerprint, WebSocketMatchesChrome159) {
  same_as_chrome("chrome-159-websocket-hello.bin", HelloProfile::chrome_websocket);
}

TEST(Fingerprint, ExtensionOrderIsPermuted) {
  std::vector<std::vector<std::uint16_t>> orders;
  for (int i = 0; i < 5; ++i) {
    orders.push_back(dissect(ours(HelloProfile::chrome)).extensions);
  }
  std::sort(orders.begin(), orders.end());
  EXPECT_GT(std::unique(orders.begin(), orders.end()) - orders.begin(), 1);
}

}
