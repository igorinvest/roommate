#include <gtest/gtest.h>

#include "core/wire/proto.hpp"

namespace proto = roommate::core::proto;

template <typename T>
T roundtrip(const T& in) {
  auto json = proto::encode(in);
  auto out = proto::decode(json);
  EXPECT_TRUE(out.has_value()) << json;
  return std::get<T>(*out);
}

TEST(Proto, AllMessagesRoundTrip) {
  EXPECT_EQ(roundtrip(proto::Connect{"tok", std::nullopt}).token, "tok");
  EXPECT_EQ(roundtrip(proto::Connect{"tok", std::string("sid")}).resume_session_id, "sid");
  EXPECT_EQ(roundtrip(proto::Challenge{"bm9uY2U"}).nonce, "bm9uY2U");
  EXPECT_EQ(roundtrip(proto::Auth{"cHJvb2Y"}).proof, "cHJvb2Y");
  auto s = roundtrip(proto::SessionInfo{"sid", {"1.1.1.1", "8.8.8.8"}, 1280});
  EXPECT_EQ(s.dns.size(), 2u);
  EXPECT_EQ(s.mtu, 1280u);
  auto o = roundtrip(proto::UdpOffer{{{"203.0.113.1", 443}, {"vpn.example", 8443}}, "qt", 1700000000, "h3"});
  ASSERT_EQ(o.endpoints.size(), 2u);
  EXPECT_EQ(o.endpoints[1].port, 8443);
  EXPECT_EQ(o.token_expiry, 1700000000u);
  EXPECT_EQ(roundtrip(proto::SwitchTransport{"wss", 2}).to, "wss");
  EXPECT_EQ(roundtrip(proto::Ping{7, "xx"}).id, 7u);
  EXPECT_EQ(roundtrip(proto::Pong{7, ""}).id, 7u);
  EXPECT_EQ(roundtrip(proto::ErrorMessage{1}).code, 1u);
  proto::Ways ways;
  ways.websocket = proto::WebSocketOffer{"vpn.test", 8443, "/x"};
  ways = roundtrip(ways);
  EXPECT_FALSE(ways.reality);
  ASSERT_TRUE(ways.websocket);
  EXPECT_EQ(ways.websocket->port, 8443);
  EXPECT_EQ(ways.websocket->path, "/x");
  EXPECT_FALSE(ways.streams);
  ways.streams = ways.everything = true;
  ways = roundtrip(ways);
  EXPECT_TRUE(ways.streams && ways.everything);
  auto rc = roundtrip(proto::RouteCatalog{"v2", "abcd"});
  EXPECT_EQ(rc.version, "v2");
  EXPECT_EQ(rc.sha256, "abcd");
  EXPECT_EQ(roundtrip(proto::CatalogRequest{"v2"}).version, "v2");
  auto cat = roundtrip(proto::CatalogReply{
      "v2", {{"svc-a", "A", {"a.test"}, {}}, {"svc-b", "B", {}, {"203.0.113.11/32"}}}});
  ASSERT_EQ(cat.services.size(), 2u);
  EXPECT_EQ(cat.services[0].domains, std::vector<std::string>{"a.test"});
  EXPECT_EQ(cat.services[1].prefixes, std::vector<std::string>{"203.0.113.11/32"});
  EXPECT_EQ(roundtrip(proto::RouteSelect{{"svc-a", "svc-b"}}).services.size(), 2u);
  EXPECT_TRUE(roundtrip(proto::RouteSelect{}).services.empty());
}

TEST(Proto, TypeComesFirstAndNoNulls) {
  auto json = proto::encode(proto::Connect{"tok", std::nullopt});
  EXPECT_EQ(json.rfind("{\"type\":\"connect\"", 0), 0u) << json;
  EXPECT_EQ(json.find("null"), std::string::npos) << json;
  EXPECT_EQ(proto::encode(proto::ErrorMessage{}).find("message"), std::string::npos);
}

TEST(Proto, UnknownFieldsIgnoredUnknownTypesRejected) {
  auto m = proto::decode(R"({"type":"challenge","nonce":"n","future":{"a":[1,2]}})");
  ASSERT_TRUE(m);
  EXPECT_EQ(std::get<proto::Challenge>(*m).nonce, "n");
  EXPECT_FALSE(proto::decode(R"({"type":"something_else","x":1})"));
}

TEST(Proto, MalformedRejected) {
  EXPECT_FALSE(proto::decode("{"));
  EXPECT_FALSE(proto::decode("[]"));
  EXPECT_FALSE(proto::decode(R"({"type":"ping","id":"notanumber"})"));
  EXPECT_FALSE(proto::decode(""));
}
