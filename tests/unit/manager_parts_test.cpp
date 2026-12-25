// The server manager's parts: words, keys, authorized_keys, roommated's replies.

#include <gtest/gtest.h>
#include <openssl/bn.h>
#include <openssl/ec_key.h>
#include <openssl/ecdsa.h>
#include <openssl/nid.h>
#include <openssl/sha.h>

#include "admin/words.hpp"
#include "core/base/base64.hpp"
#include "keys.hpp"
#include "roommated.hpp"

namespace {

using namespace roommate;
using namespace roommate::manager;

TEST(AdminWords, QuotedWordsSplitBackTheSame) {
  const std::vector<std::string> words{"roommated", "config",    "set",       "x", "it's a \"test\"",   "", "$(reboot)",
                                       "a\\b",      "tab\there", "new\nline", "'", "plain-word_1.2:3@x"};
  const auto line = admin::command_line(words);
  auto back = admin::split_command(line);
  ASSERT_TRUE(back);
  EXPECT_EQ(*back, words);
  EXPECT_EQ(admin::quote("plain-word_1.2"), "plain-word_1.2");
  EXPECT_EQ(admin::quote("a b"), "'a b'");
}

TEST(AdminWords, UserNames) {
  EXPECT_TRUE(admin::valid_user_name("anna.k_2-x"));
  EXPECT_FALSE(admin::valid_user_name(""));
  EXPECT_FALSE(admin::valid_user_name("Anna K"));
  EXPECT_FALSE(admin::valid_user_name(std::string(65, 'a')));
  EXPECT_EQ(admin::user_name_from(" Anna's  MacBook Pro "), "Anna-s-MacBook-Pro");
  EXPECT_EQ(admin::user_name_from("Ёлка"), "device");
  EXPECT_TRUE(admin::valid_user_name(admin::user_name_from(std::string(100, 'x'))));
}

TEST(ManagerKeys, FingerprintMatchesSshKeygen) {
  // ssh-keygen -lf of this key: SHA256:b40D11L3bvsfcw0ecgiYnnfmixVJzQZebTMjtbwe1Uc
  auto blob = core::base64::decode("AAAAC3NzaC1lZDI1NTE5AAAAILeh1MtSA7AloWHoclBLby0QO3XMey8UbeUxLcJVAJJg");
  ASSERT_TRUE(blob);
  EXPECT_EQ(fingerprint_of_blob(std::string(blob->begin(), blob->end())),
            "SHA256:b40D11L3bvsfcw0ecgiYnnfmixVJzQZebTMjtbwe1Uc");
}

// What a platform gives (a DER signature from a P-256 key) becomes what SSH sends, and it verifies.
TEST(ManagerKeys, DerSignatureBecomesSshSignature) {
  EC_KEY* key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
  ASSERT_EQ(EC_KEY_generate_key(key), 1);
  std::array<std::uint8_t, 65> point{};
  ASSERT_EQ(EC_POINT_point2oct(EC_KEY_get0_group(key), EC_KEY_get0_public_key(key), POINT_CONVERSION_UNCOMPRESSED,
                               point.data(), point.size(), nullptr),
            65U);
  const auto blob = p256_blob(point);
  EXPECT_TRUE(public_line(blob, "c").starts_with("ecdsa-sha2-nistp256 AAAAE2VjZHNh"));

  for (int i = 0; i < 20; ++i) {  // r and s with and without the top bit set
    std::uint8_t digest[32];
    const std::string data = "challenge " + std::to_string(i);
    SHA256(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), digest);
    ECDSA_SIG* sig = ECDSA_do_sign(digest, 32, key);
    std::uint8_t* der = nullptr;
    std::size_t der_len = 0;
    ASSERT_EQ(ECDSA_SIG_to_bytes(&der, &der_len, sig), 1);
    auto ssh = ssh_ecdsa_signature(std::span<const std::uint8_t>(der, der_len));
    ASSERT_TRUE(ssh);
    // Read r and s back from the SSH form and verify.
    auto read_mpint = [&](std::size_t& at) {
      const auto* p = reinterpret_cast<const std::uint8_t*>(ssh->data()) + at;
      const std::size_t len = std::size_t{p[0]} << 24 | std::size_t{p[1]} << 16 | std::size_t{p[2]} << 8 | p[3];
      EXPECT_TRUE(len == 0 || (p[4] & 0x80) == 0) << "mpint must not look negative";
      at += 4 + len;
      return BN_bin2bn(p + 4, len, nullptr);
    };
    std::size_t at = 0;
    BIGNUM* r = read_mpint(at);
    BIGNUM* s = read_mpint(at);
    EXPECT_EQ(at, ssh->size());
    ECDSA_SIG* back = ECDSA_SIG_new();
    ECDSA_SIG_set0(back, r, s);
    EXPECT_EQ(ECDSA_do_verify(digest, 32, back, key), 1);
    ECDSA_SIG_free(back);
    ECDSA_SIG_free(sig);
    OPENSSL_free(der);
  }
  EC_KEY_free(key);
  const std::uint8_t junk[] = {0x30, 0x02, 0x01, 0x00};
  EXPECT_FALSE(ssh_ecdsa_signature(junk));
}

TEST(ManagerKeys, AuthorizedKeysLines) {
  const std::string text =
      "# my keys\n"
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILeh1MtSA7AloWHoclBLby0QO3XMey8UbeUxLcJVAJJg admin@laptop\n"
      "command=\"/usr/sbin/roommated remote\",restrict ssh-ed25519 "
      "AAAAC3NzaC1lZDI1NTE5AAAAILeh1MtSA7AloWHoclBLby0QO3XMey8UbeUxLcJVAJJg roommate-app Phone 2026-12-23\n"
      "from=\"10.0.0.1 ,x\" ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILeh1MtSA7AloWHoclBLby0QO3XMey8UbeUxLcJVAJJg "
      "roommate-app Mac 2026-12-01\n"
      "\n";
  const auto lines = parse_authorized_keys(text);
  ASSERT_EQ(lines.size(), 5U);
  EXPECT_TRUE(lines[0].blob.empty());
  EXPECT_EQ(lines[1].comment, "admin@laptop");
  EXPECT_FALSE(lines[1].is_app());
  EXPECT_TRUE(lines[2].is_app());
  EXPECT_TRUE(lines[2].is_limited());
  EXPECT_EQ(lines[2].comment, "roommate-app Phone 2026-12-23");
  EXPECT_EQ(lines[3].options, "from=\"10.0.0.1 ,x\"");
  EXPECT_FALSE(lines[3].is_limited());
  EXPECT_EQ(render_authorized_keys(lines), text) << "an unchanged file writes back the same";
  EXPECT_EQ(render_authorized_keys(parse_authorized_keys("ssh-ed25519 AAAA x")), "ssh-ed25519 AAAA x\n");
  EXPECT_EQ(app_key_comment("Mac\nmini ", "2026-12-23"), "roommate-app Mac mini 2026-12-23");
  EXPECT_EQ(limited_line("ssh-ed25519 AAAA x"), "command=\"/usr/sbin/roommated remote\",restrict ssh-ed25519 AAAA x");
}

TEST(ManagerReplies, ErrorReplyOnlyWhenNothingElse) {
  EXPECT_TRUE(error_reply(R"({"error":{"key":"x","message":"m","file":""}})"
                          "\n"));
  EXPECT_FALSE(error_reply(R"({"configured":false,"error":{"key":"","message":"m","file":""},"users":[]})"));
  EXPECT_FALSE(error_reply("not json"));
}

TEST(ManagerReplies, ValueText) {
  EXPECT_EQ(value_text(admin::ConfigValue(std::vector<std::string>{"1.1.1.1", "9.9.9.9"})), "1.1.1.1, 9.9.9.9");
  EXPECT_EQ(value_text(admin::ConfigValue(true)), "true");
  EXPECT_EQ(value_text(admin::ConfigValue(std::int64_t{1280})), "1280");
}

}
