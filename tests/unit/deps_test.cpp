#include <gtest/gtest.h>

#include <nghttp2/nghttp2.h>
#include <nghttp3/nghttp3.h>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_boringssl.h>
#include <openssl/ssl.h>

TEST(Deps, QuicStackLinksWithBoringSsl) {
  SSL_CTX* ctx = SSL_CTX_new(TLS_method());
  ASSERT_NE(ctx, nullptr);
  EXPECT_EQ(ngtcp2_crypto_boringssl_configure_server_context(ctx), 0);
  SSL_CTX_free(ctx);
  EXPECT_NE(ngtcp2_version(0), nullptr);
  EXPECT_NE(nghttp3_version(0), nullptr);
}

TEST(Deps, Http2Links) { EXPECT_NE(nghttp2_version(0), nullptr); }
