#include <gtest/gtest.h>

#include "core/base/text.hpp"

using namespace roommate::core;

TEST(Text, LowerAndTrim) {
  EXPECT_EQ(ascii_lower("WwW.Example.COM"), "www.example.com");
  EXPECT_EQ(trim("  a b \t\r\n"), "a b");
  EXPECT_EQ(trim(" \t"), "");
}

TEST(Text, Hex) {
  const std::uint8_t b[] = {0x00, 0xab, 0x7f};
  EXPECT_EQ(hex_encode(b), "00ab7f");
  auto d = hex_decode("00AB7f");
  ASSERT_TRUE(d);
  EXPECT_EQ(*d, std::vector<std::uint8_t>({0x00, 0xab, 0x7f}));
  EXPECT_FALSE(hex_decode("abc"));
  EXPECT_FALSE(hex_decode("zz"));
  EXPECT_TRUE(hex_decode("") && hex_decode("")->empty());
}

TEST(Text, Ports) {
  EXPECT_EQ(parse_port("443"), 443);
  EXPECT_FALSE(parse_port("0"));
  EXPECT_FALSE(parse_port("65536"));
  EXPECT_FALSE(parse_port("abc"));
  EXPECT_FALSE(parse_port(""));
  EXPECT_FALSE(parse_port("-1"));
  auto hp = split_host_port("www.example.com:8443");
  ASSERT_TRUE(hp);
  EXPECT_EQ(hp->first, "www.example.com");
  EXPECT_EQ(hp->second, 8443);
  EXPECT_FALSE(split_host_port("www.example.com"));
  EXPECT_FALSE(split_host_port("www.example.com:abc"));
  EXPECT_FALSE(split_host_port(":443"));
}

TEST(Text, HostNames) {
  EXPECT_TRUE(valid_host_name("vpn.example.com"));
  EXPECT_TRUE(valid_host_name("127.0.0.1"));
  EXPECT_TRUE(valid_host_name("a-b.example"));
  EXPECT_FALSE(valid_host_name("localhost"));
  EXPECT_FALSE(valid_host_name(".example.com"));
  EXPECT_FALSE(valid_host_name("example.com."));
  EXPECT_FALSE(valid_host_name("a..b"));
  EXPECT_FALSE(valid_host_name("-a.example"));
  EXPECT_FALSE(valid_host_name("a-.example"));
  EXPECT_FALSE(valid_host_name("a_b.example"));
  EXPECT_FALSE(valid_host_name(std::string(64, 'a') + ".example"));
  EXPECT_FALSE(valid_host_name(""));
}

TEST(Text, PathsAndDomains) {
  EXPECT_TRUE(valid_url_path("/tunnel"));
  EXPECT_TRUE(valid_url_path("/a/b-c_d.e"));
  EXPECT_FALSE(valid_url_path("/"));
  EXPECT_FALSE(valid_url_path("tunnel"));
  EXPECT_FALSE(valid_url_path("/a b"));
  EXPECT_FALSE(valid_url_path("/" + std::string(64, 'a')));
  EXPECT_EQ(normalize_domain("Video.Example.."), "video.example");
  EXPECT_EQ(normalize_domain("."), "");
}
