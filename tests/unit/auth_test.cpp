#include <string>

#include <gtest/gtest.h>

#include "core/base/crypto.hpp"
#include "core/wire/auth.hpp"

namespace auth = roommate::core::auth;
namespace crypto = roommate::core::crypto;

TEST(Crypto, HmacSha256Rfc4231Case2) {
  auto d =
      crypto::hmac_sha256(crypto::bytes("Jefe"), {crypto::bytes("what do ya want "), crypto::bytes("for nothing?")});
  const std::array<std::uint8_t, 32> want = {0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e, 0x6a, 0x04, 0x24,
                                             0x26, 0x08, 0x95, 0x75, 0xc7, 0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27,
                                             0x39, 0x83, 0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43};
  EXPECT_EQ(d, want);
}

TEST(Auth, ProofVerifiesOnlyWithSameInputs) {
  auto secret = crypto::random_array<32>();
  auto nonce = crypto::random_array<32>();
  const std::string token = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
  auto proof = auth::login_proof(secret, nonce, token);
  EXPECT_TRUE(auth::verify_login(secret, nonce, token, proof));
  auto other = crypto::random_array<32>();
  EXPECT_FALSE(auth::verify_login(other, nonce, token, proof));
  EXPECT_FALSE(auth::verify_login(secret, other, token, proof));
  EXPECT_FALSE(auth::verify_login(secret, nonce, "BAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", proof));
  EXPECT_FALSE(auth::verify_login(secret, nonce, token, std::span(proof).first(31)));
}

TEST(Auth, TokenFormat) {
  EXPECT_TRUE(auth::valid_token_format("abcdefghijklmnopqrstuvwxyz012-_A"));
  EXPECT_FALSE(auth::valid_token_format("abcdefghijklmnopqrstuvwxyz012-_"));
  EXPECT_FALSE(auth::valid_token_format("abcdefghijklmnopqrstuvwxyz012+/A"));
}
