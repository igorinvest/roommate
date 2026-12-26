#include <gtest/gtest.h>

#include <cstring>
#include <ctime>

#include <openssl/bio.h>
#include <openssl/pool.h>
#include <openssl/ssl.h>

#include "core/reality/hello.hpp"
#include "core/reality/reality.hpp"

namespace {

using namespace roommate::core;

std::vector<std::uint8_t> drain(BIO* b) {
  std::vector<std::uint8_t> out;
  std::uint8_t buf[4096];
  int n = 0;
  while ((n = BIO_read(b, buf, sizeof(buf))) > 0) {
    out.insert(out.end(), buf, buf + n);
  }
  return out;
}

struct ClientCtx {
  reality::Key server_pub{};
  reality::ShortId short_id{};
  std::uint32_t time = 0;
  std::optional<reality::Secrets> secrets;
  bool verified = false;
};

int on_session_id(SSL* ssl, const std::uint8_t* priv, const std::uint8_t* pub, std::uint8_t* sid, std::size_t len,
                  void* arg) {
  (void)ssl;
  auto* c = static_cast<ClientCtx*>(arg);
  reality::Key p{}, share{};
  std::memcpy(p.data(), priv, 32);
  std::memcpy(share.data(), pub, 32);
  c->secrets = reality::derive(p, c->server_pub, share);
  if (!c->secrets || len != 32) {
    return 0;
  }
  const auto sealed = reality::seal(*c->secrets, share, reality::Stamp{reality::stamp_version, c->time, c->short_id});
  std::memcpy(sid, sealed.data(), 32);
  return 1;
}

int ex_index() {
  static const int idx = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
  return idx;
}

ssl_verify_result_t on_verify(SSL* ssl, std::uint8_t* alert) {
  auto* c = static_cast<ClientCtx*>(SSL_get_ex_data(ssl, ex_index()));
  const STACK_OF(CRYPTO_BUFFER)* chain = SSL_get0_peer_certificates(ssl);
  if (c == nullptr || !c->secrets || chain == nullptr || sk_CRYPTO_BUFFER_num(chain) < 1) {
    *alert = SSL_AD_BAD_CERTIFICATE;
    return ssl_verify_invalid;
  }
  const CRYPTO_BUFFER* leaf = sk_CRYPTO_BUFFER_value(chain, 0);
  if (!reality::verify_cert(std::span(CRYPTO_BUFFER_data(leaf), CRYPTO_BUFFER_len(leaf)), *c->secrets)) {
    *alert = SSL_AD_BAD_CERTIFICATE;
    return ssl_verify_invalid;
  }
  c->verified = true;
  return ssl_verify_ok;
}

struct Client {
  bssl::UniquePtr<SSL_CTX> ctx{SSL_CTX_new(TLS_method())};
  bssl::UniquePtr<SSL> ssl;
  BIO* in = nullptr;
  BIO* out = nullptr;
  ClientCtx c;

  explicit Client(const reality::Key& server_pub, bool hook = true) {
    c.server_pub = server_pub;
    c.short_id = {1, 2, 3, 4, 5, 6, 7, 8};
    c.time = static_cast<std::uint32_t>(std::time(nullptr));
    SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION);
    ssl.reset(SSL_new(ctx.get()));
    in = BIO_new(BIO_s_mem());
    out = BIO_new(BIO_s_mem());
    SSL_set_bio(ssl.get(), in, out);
    SSL_set_connect_state(ssl.get());
    SSL_set_tlsext_host_name(ssl.get(), "www.example.com");
    const std::uint16_t groups[] = {SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519};
    SSL_set1_group_ids(ssl.get(), groups, 2);
    SSL_set1_client_key_shares(ssl.get(), groups, 2);
    SSL_set_ex_data(ssl.get(), ex_index(), &c);
    SSL_set_custom_verify(ssl.get(), SSL_VERIFY_PEER, on_verify);
    if (hook) {
      SSL_set_client_session_id_cb(ssl.get(), on_session_id, &c);
    }
  }

  std::vector<std::uint8_t> step(std::span<const std::uint8_t> from_server) {
    if (!from_server.empty()) {
      BIO_write(in, from_server.data(), static_cast<int>(from_server.size()));
    }
    SSL_do_handshake(ssl.get());
    return drain(out);
  }
};

struct Server {
  bssl::UniquePtr<SSL_CTX> ctx{SSL_CTX_new(TLS_method())};
  bssl::UniquePtr<SSL> ssl;
  BIO* in = nullptr;
  BIO* out = nullptr;

  Server(const reality::CertKey& key, const std::vector<std::uint8_t>& cert) {
    SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION);
    ssl.reset(SSL_new(ctx.get()));
    in = BIO_new(BIO_s_mem());
    out = BIO_new(BIO_s_mem());
    SSL_set_bio(ssl.get(), in, out);
    SSL_set_accept_state(ssl.get());
    EXPECT_EQ(SSL_use_certificate_ASN1(ssl.get(), cert.data(), cert.size()), 1);
    EXPECT_EQ(SSL_use_PrivateKey_ASN1(key.pkey_type(), ssl.get(), key.private_der().data(), key.private_der().size()),
              1);
  }

  std::vector<std::uint8_t> step(std::span<const std::uint8_t> from_client) {
    if (!from_client.empty()) {
      BIO_write(in, from_client.data(), static_cast<int>(from_client.size()));
    }
    SSL_do_handshake(ssl.get());
    return drain(out);
  }
};

TEST(Reality, LowOrderShareRejected) {
  auto server = reality::generate_key();
  reality::Key zero{};
  EXPECT_FALSE(reality::derive(server.priv, zero, zero));
}

TEST(Reality, OpenRejectsTamperAndWrongShare) {
  auto server = reality::generate_key();
  auto client = reality::generate_key();
  auto s = *reality::derive(client.priv, server.pub, client.pub);
  auto sid = reality::seal(s, client.pub, reality::Stamp{});
  auto bad = sid;
  bad[5] ^= 1;
  EXPECT_FALSE(reality::open(s, client.pub, bad));
  auto other = reality::generate_key();
  EXPECT_FALSE(reality::open(s, other.pub, sid));
  EXPECT_FALSE(reality::open(s, client.pub, std::span(sid).first(31)));
  std::array<std::uint8_t, 32> random{};
  random.fill(0x5a);
  EXPECT_FALSE(reality::open(s, client.pub, random));
}

TEST(Reality, CertMacVerifies) {
  reality::CertKey key;
  ASSERT_TRUE(key.valid());
  auto server = reality::generate_key();
  auto client = reality::generate_key();
  auto s = *reality::derive(client.priv, server.pub, client.pub);
  auto der = key.issue("www.example.com", s);
  ASSERT_FALSE(der.empty());
  EXPECT_TRUE(reality::verify_cert(der, s));
  auto other = *reality::derive(reality::generate_key().priv, server.pub, client.pub);
  EXPECT_FALSE(reality::verify_cert(der, other));
  auto bad = der;
  bad[bad.size() - 1] ^= 1;
  EXPECT_FALSE(reality::verify_cert(bad, s));
  EXPECT_FALSE(reality::verify_cert(std::span(der).first(der.size() - 1), s));
}

TEST(Reality, ReplayCache) {
  reality::ReplayCache rc(std::chrono::seconds(10), 4);
  auto t = std::chrono::steady_clock::time_point{};
  reality::SessionIdBytes a{}, b{};
  a[0] = 1;
  b[0] = 2;
  EXPECT_TRUE(rc.insert(a, t));
  EXPECT_FALSE(rc.insert(a, t + std::chrono::seconds(5)));
  EXPECT_TRUE(rc.insert(b, t));
  EXPECT_TRUE(rc.insert(a, t + std::chrono::seconds(11)));
}

TEST(Hello, RejectsGarbageAndWaitsForMore) {
  std::vector<std::uint8_t> http = {'G', 'E', 'T', ' ', '/', ' ', 'H'};
  EXPECT_EQ(hello::parse(http).status, hello::Status::invalid);
  std::vector<std::uint8_t> partial = {22, 3, 1};
  EXPECT_EQ(hello::parse(partial).status, hello::Status::need_more);
  std::vector<std::uint8_t> huge = {22, 3, 1, 0xff, 0xff};
  EXPECT_EQ(hello::parse(huge).status, hello::Status::invalid);
  std::vector<std::uint8_t> not_hello = {22, 3, 3, 0, 4, 2, 0, 0, 0};
  EXPECT_EQ(hello::parse(not_hello).status, hello::Status::invalid);
}

TEST(Hello, ParsesBoringSslHelloInPiecesAndAcrossRecords) {
  auto server = reality::generate_key();
  Client c(server.pub, false);
  auto ch = c.step({});
  ASSERT_GT(ch.size(), 100u);
  for (std::size_t cut : {std::size_t{1}, std::size_t{5}, std::size_t{60}, ch.size() - 1}) {
    EXPECT_EQ(hello::parse(std::span(ch).first(cut)).status, hello::Status::need_more) << cut;
  }
  auto p = hello::parse(ch);
  ASSERT_EQ(p.status, hello::Status::ok);
  EXPECT_EQ(p.consumed, ch.size());
  EXPECT_EQ(p.hello.sni, "www.example.com");
  EXPECT_TRUE(p.hello.tls13);
  ASSERT_TRUE(p.hello.x25519);
  EXPECT_EQ(p.hello.session_id.size(), 32u);

  const std::size_t body = ch.size() - 5;
  const std::size_t half = body / 2;
  std::vector<std::uint8_t> split;
  auto rec = [&](std::size_t from, std::size_t n) {
    split.insert(split.end(), {22, 3, 1, static_cast<std::uint8_t>(n >> 8), static_cast<std::uint8_t>(n)});
    auto first = std::span(ch).subspan(5 + from, n);
    split.insert(split.end(), first.begin(), first.end());
  };
  rec(0, half);
  rec(half, body - half);
  auto q = hello::parse(split);
  ASSERT_EQ(q.status, hello::Status::ok);
  EXPECT_EQ(q.consumed, split.size());
  EXPECT_EQ(q.hello.x25519, p.hello.x25519);
}

// A hello that offers protocols, with the list as given.
std::vector<std::uint8_t> hello_with_alpn(std::vector<std::uint8_t> list) {
  std::vector<std::uint8_t> body(2 + 32, 3);
  const auto n = static_cast<std::uint8_t>(list.size());
  body.insert(body.end(), {0, 0, 2, 0x13, 0x01, 1, 0, 0, static_cast<std::uint8_t>(n + 4), 0, 16, 0, n});
  body.insert(body.end(), list.begin(), list.end());
  const auto size = static_cast<std::uint8_t>(body.size());
  std::vector<std::uint8_t> out = {22, 3, 1, 0, static_cast<std::uint8_t>(size + 4), 1, 0, 0, size};
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

TEST(Hello, OfferedProtocols) {
  const auto good = hello::parse(hello_with_alpn({0, 12, 2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'}));
  ASSERT_EQ(good.status, hello::Status::ok);
  EXPECT_EQ(good.hello.alpn, (std::vector<std::string>{"h2", "http/1.1"}));
  for (const auto& bad : std::vector<std::vector<std::uint8_t>>{
           {0, 4, 2, 'h', '2'}, {0, 3, 3, 'h', '2'}, {0, 1, 0}, {0, 2, 2, 'h', '2'}, {0}}) {
    EXPECT_EQ(hello::parse(hello_with_alpn(bad)).status, hello::Status::invalid);
  }
}

TEST(Reality, FullHandshakeWithHiddenAuth) {
  auto server_key = reality::generate_key();
  reality::CertKey cert_key;
  Client c(server_key.pub);
  auto ch = c.step({});
  auto p = hello::parse(ch);
  ASSERT_EQ(p.status, hello::Status::ok);
  ASSERT_TRUE(p.hello.x25519);
  auto secrets = reality::derive(server_key.priv, *p.hello.x25519, *p.hello.x25519);
  ASSERT_TRUE(secrets);
  auto stamp = reality::open(*secrets, *p.hello.x25519, p.hello.session_id);
  ASSERT_TRUE(stamp);
  EXPECT_EQ(stamp->short_id, c.c.short_id);
  EXPECT_EQ(stamp->time, c.c.time);

  Server s(cert_key, cert_key.issue(p.hello.sni, *secrets));
  auto to_client = s.step(ch);
  ASSERT_FALSE(to_client.empty());
  auto to_server = c.step(to_client);
  s.step(to_server);
  EXPECT_TRUE(c.c.verified);
  EXPECT_EQ(SSL_is_init_finished(c.ssl.get()), 1);
  EXPECT_EQ(SSL_is_init_finished(s.ssl.get()), 1);
  EXPECT_EQ(SSL_version(c.ssl.get()), TLS1_3_VERSION);

  const std::uint8_t msg[] = {1, 2, 3, 4};
  ASSERT_EQ(SSL_write(c.ssl.get(), msg, 4), 4);
  auto wire = drain(c.out);
  BIO_write(s.in, wire.data(), static_cast<int>(wire.size()));
  std::uint8_t got[16];
  ASSERT_EQ(SSL_read(s.ssl.get(), got, sizeof(got)), 4);
  EXPECT_EQ(std::memcmp(got, msg, 4), 0);
}

TEST(Reality, PaddedCertReachesTargetSize) {
  reality::CertKey key;
  auto server = reality::generate_key();
  auto client = reality::generate_key();
  auto s = *reality::derive(client.priv, server.pub, client.pub);
  const auto plain = key.issue("www.example.com", s);
  for (std::size_t target : {std::size_t{1500}, std::size_t{3800}, std::size_t{6000}}) {
    auto der = key.issue("www.example.com", s, target);
    EXPECT_GE(der.size() + 2, target) << target;
    EXPECT_LE(der.size(), target + 2) << target;
    EXPECT_TRUE(reality::verify_cert(der, s));
  }
  EXPECT_EQ(key.issue("www.example.com", s, 10).size(), plain.size());
}

TEST(Reality, RsaKeyHandshake) {
  auto server_key = reality::generate_key();
  reality::CertKey cert_key(reality::CertKind::rsa2048);
  ASSERT_TRUE(cert_key.valid());
  EXPECT_EQ(cert_key.pkey_type(), EVP_PKEY_RSA);
  Client c(server_key.pub);
  auto ch = c.step({});
  auto p = hello::parse(ch);
  ASSERT_EQ(p.status, hello::Status::ok);
  auto secrets = reality::derive(server_key.priv, *p.hello.x25519, *p.hello.x25519);
  ASSERT_TRUE(secrets);
  Server s(cert_key, cert_key.issue(p.hello.sni, *secrets, 4000));
  auto to_client = s.step(ch);
  s.step(c.step(to_client));
  EXPECT_TRUE(c.c.verified);
  EXPECT_EQ(SSL_is_init_finished(c.ssl.get()), 1);
}

TEST(Reality, WrongServerKeyFailsClientVerify) {
  auto server_key = reality::generate_key();
  auto imposter = reality::generate_key();
  reality::CertKey cert_key;
  Client c(server_key.pub);
  auto ch = c.step({});
  auto p = hello::parse(ch);
  ASSERT_EQ(p.status, hello::Status::ok);
  auto secrets = reality::derive(imposter.priv, *p.hello.x25519, *p.hello.x25519);
  ASSERT_TRUE(secrets);
  EXPECT_FALSE(reality::open(*secrets, *p.hello.x25519, p.hello.session_id));
  Server s(cert_key, cert_key.issue(p.hello.sni, *secrets));
  auto to_client = s.step(ch);
  c.step(to_client);
  EXPECT_FALSE(c.c.verified);
  EXPECT_NE(SSL_is_init_finished(c.ssl.get()), 1);
}

}
