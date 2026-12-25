#include "core/reality/fingerprint.hpp"

#include <array>
#include <span>

#include <brotli/decode.h>
#include <openssl/pool.h>
#include <openssl/ssl.h>

namespace roommate::core::fingerprint {

namespace {

constexpr std::uint8_t alpn[] = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
constexpr std::uint8_t alpn_websocket[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
constexpr std::uint8_t h2[] = {'h', '2'};

constexpr std::uint16_t groups[] = {SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519, SSL_GROUP_SECP256R1,
                                    SSL_GROUP_SECP384R1};
constexpr std::uint16_t shares[] = {SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519};

constexpr std::uint16_t sigalgs[] = {
    SSL_SIGN_ML_DSA_44,
    SSL_SIGN_ML_DSA_65,
    SSL_SIGN_ML_DSA_87,
    SSL_SIGN_ECDSA_SECP256R1_SHA256,
    SSL_SIGN_RSA_PSS_RSAE_SHA256,
    SSL_SIGN_RSA_PKCS1_SHA256,
    SSL_SIGN_ECDSA_SECP384R1_SHA384,
    SSL_SIGN_RSA_PSS_RSAE_SHA384,
    SSL_SIGN_RSA_PKCS1_SHA384,
    SSL_SIGN_RSA_PSS_RSAE_SHA512,
    SSL_SIGN_RSA_PKCS1_SHA512,
};

constexpr std::uint8_t trust_anchors[] = {
    0x05, 0x82, 0xdf, 0x13, 0x02, 0x01, 0x05, 0x82, 0xdf, 0x13, 0x02, 0x06, 0x05, 0x82, 0xdf, 0x13, 0x02, 0x0d, 0x05,
    0x82, 0xdf, 0x13, 0x02, 0x0e, 0x05, 0x82, 0xdf, 0x13, 0x02, 0x0f, 0x05, 0x82, 0xdf, 0x13, 0x02, 0x12, 0x05, 0x82,
    0xdf, 0x13, 0x02, 0x13, 0x05, 0x82, 0xdf, 0x13, 0x02, 0x14, 0x08, 0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x07,
    0x08, 0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x08, 0x08, 0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x09, 0x08,
    0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x0a, 0x08, 0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x0b, 0x08, 0x83,
    0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x0c, 0x08, 0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x0d, 0x08, 0x83, 0x9a,
    0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x12, 0x08, 0x83, 0x9a, 0x64, 0x8c, 0x9b, 0x2d, 0x01, 0x13, 0x04, 0xd6, 0x79, 0x09,
    0x01, 0x04, 0xd6, 0x79, 0x09, 0x04, 0x04, 0xd6, 0x79, 0x09, 0x05, 0x04, 0xd6, 0x79, 0x09, 0x06, 0x04, 0xd6, 0x79,
    0x09, 0x07, 0x04, 0xd6, 0x79, 0x09, 0x08, 0x04, 0xd6, 0x79, 0x09, 0x0a, 0x04, 0xd6, 0x79, 0x09, 0x0b, 0x04, 0xd6,
    0x79, 0x09, 0x0c, 0x04, 0xd6, 0x79, 0x09, 0x0d, 0x04, 0xd6, 0x79, 0x09, 0x0f,
};

constexpr std::size_t max_certificate = 1u << 20;

int brotli_decompress(SSL*, CRYPTO_BUFFER** out, std::size_t uncompressed_len, const std::uint8_t* in,
                      std::size_t in_len) {
  if (uncompressed_len == 0 || uncompressed_len > max_certificate) {
    return 0;
  }
  std::uint8_t* data = nullptr;
  bssl::UniquePtr<CRYPTO_BUFFER> buf(CRYPTO_BUFFER_alloc(&data, uncompressed_len));
  if (!buf) {
    return 0;
  }
  std::size_t len = uncompressed_len;
  if (BrotliDecoderDecompress(in_len, in, &len, data) != BROTLI_DECODER_RESULT_SUCCESS || len != uncompressed_len) {
    return 0;
  }
  *out = buf.release();
  return 1;
}

}

bool configure_ctx(SSL_CTX* ctx, HelloProfile p) {
  const std::span<const std::uint8_t> protocols =
      p == HelloProfile::chrome ? std::span<const std::uint8_t>(alpn) : std::span<const std::uint8_t>(alpn_websocket);
  return SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) == 1 &&
         SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION) == 1 &&
         SSL_CTX_set_strict_cipher_list(ctx, "ALL:!aPSK:!ECDSA+SHA1:!3DES") == 1 &&
         SSL_CTX_set_verify_algorithm_prefs(ctx, sigalgs, std::size(sigalgs)) == 1 &&
         SSL_CTX_set_alpn_protos(ctx, protocols.data(), protocols.size()) == 0 &&
         SSL_CTX_add_cert_compression_alg(ctx, TLSEXT_cert_compression_brotli, nullptr, brotli_decompress) == 1 &&
         (SSL_CTX_set_grease_enabled(ctx, 1), SSL_CTX_set_permute_extensions(ctx, 1), true);
}

bool configure_ssl(SSL* ssl, HelloProfile p) {
  if (SSL_set1_group_ids(ssl, groups, std::size(groups)) != 1 ||
      SSL_set1_client_key_shares(ssl, shares, std::size(shares)) != 1 ||
      (p == HelloProfile::chrome && SSL_add_application_settings(ssl, h2, sizeof(h2), nullptr, 0) != 1) ||
      SSL_set1_requested_trust_anchors(ssl, trust_anchors, sizeof(trust_anchors)) != 1) {
    return false;
  }
  SSL_set_alps_use_new_codepoint(ssl, 1);
  SSL_enable_ocsp_stapling(ssl);
  SSL_enable_signed_cert_timestamps(ssl);
  SSL_set_enable_ech_grease(ssl, 1);
  return true;
}

}
