#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "core/base/base64.hpp"

namespace b64 = roommate::core::base64;

namespace {
std::vector<std::uint8_t> bytes(std::string_view s) { return {s.begin(), s.end()}; }
}

TEST(Base64, Rfc4648Vectors) {
  const std::vector<std::pair<std::string, std::string>> v = {{"", ""},
                                                              {"f", "Zg=="},
                                                              {"fo", "Zm8="},
                                                              {"foo", "Zm9v"},
                                                              {"foob", "Zm9vYg=="},
                                                              {"fooba", "Zm9vYmE="},
                                                              {"foobar", "Zm9vYmFy"}};
  for (const auto& [plain, enc] : v) {
    EXPECT_EQ(b64::encode(bytes(plain)), enc);
    auto d = b64::decode(enc);
    ASSERT_TRUE(d);
    EXPECT_EQ(*d, bytes(plain));
  }
}

TEST(Base64, UrlAlphabetWithoutPadding) {
  const std::vector<std::uint8_t> in = {0xfb, 0xff, 0xbf};
  EXPECT_EQ(b64::encode(in, true), "-_-_");
  EXPECT_EQ(b64::encode(in), "+/+/");
  auto d = b64::decode("-_-_");
  ASSERT_TRUE(d);
  EXPECT_EQ(*d, in);
  EXPECT_EQ(b64::encode(bytes("f"), true), "Zg");
}

TEST(Base64, RejectsGarbage) {
  EXPECT_FALSE(b64::decode("Zm9v!"));
  EXPECT_FALSE(b64::decode("Z"));
  EXPECT_FALSE(b64::decode("Zh=="));
}

#include "client/profile/import_link.hpp"

TEST(ImportLink, RoundTripsAConfig) {
  const std::string config = "server = \"vpn.test\"\nsecret = \"a+b/c==\"\n";
  const auto link = roommate::client::import_link::make(config);
  EXPECT_TRUE(link.starts_with("roommate://import/"));
  EXPECT_EQ(link.substr(18).find_first_of("+/= \n"), std::string::npos);
  EXPECT_EQ(roommate::client::import_link::parse(link + "\n"), config);
  EXPECT_FALSE(roommate::client::import_link::parse("roommate://import/"));
  EXPECT_FALSE(roommate::client::import_link::parse("https://example.test/x"));
  EXPECT_FALSE(roommate::client::import_link::parse("roommate://import/%%%"));
}
