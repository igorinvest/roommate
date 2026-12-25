#include <gtest/gtest.h>

#include "client/profile/profile.hpp"

using namespace roommate::client;

namespace {

const std::string token = "abcdefghijklmnopqrstuvwxyz012345";
const std::string secret = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";
const std::string key = "BwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc";

std::string common() { return "token = \"" + token + "\"\nsecret = \"" + secret + "\"\n"; }
std::string minimal() { return common() + "[websocket]\nserver = \"vpn.test\"\n"; }

std::string both() {
  return common() + "\n[reality]\nserver = \"203.0.113.5\"\nsni = \"site.test\"\npublic_key = \"" + key +
         "\"\nshort_id = \"a1b2\"\n\n[websocket]\nserver = \"vpn.test\"\npath = \"/x\"\n";
}

ProfileError error_of(const std::string& text) {
  auto p = parse_profile(text);
  EXPECT_FALSE(p) << text;
  return p ? ProfileError{} : p.error();
}

}

TEST(Profile, MinimalProfileGetsDefaults) {
  auto p = parse_profile(minimal());
  ASSERT_TRUE(p);
  ASSERT_TRUE(p->websocket);
  EXPECT_FALSE(p->reality);
  EXPECT_EQ(p->websocket->port, 443);
  EXPECT_EQ(p->websocket->path, "/tunnel");
  EXPECT_TRUE(p->websocket->quic);
  EXPECT_EQ(p->chosen(), Way::websocket);
  EXPECT_TRUE(p->server_dns);
  EXPECT_EQ(p->routing, Routing::listed);
  EXPECT_EQ(p->data_path, DataPath::automatic);
  EXPECT_EQ(p->secret.size(), 32u);
  const auto s = settings_from(*p);
  EXPECT_EQ(s.server, "vpn.test");
  EXPECT_EQ(s.sni, "vpn.test");
  EXPECT_TRUE(s.quic);
  EXPECT_TRUE(s.stream_data);
  EXPECT_FALSE(s.reality);
}

TEST(Profile, BothWaysInAndTheChoice) {
  auto p = parse_profile(both());
  ASSERT_TRUE(p) << p.error().key;
  EXPECT_EQ(p->ways(), (std::vector<Way>{Way::reality, Way::websocket}));
  EXPECT_EQ(p->chosen(), Way::reality);
  EXPECT_EQ(p->server(), "203.0.113.5");
  EXPECT_TRUE(settings_from(*p).reality);

  p = parse_profile("way = \"websocket\"\n" + both());
  ASSERT_TRUE(p);
  EXPECT_EQ(p->chosen(), Way::websocket);
  EXPECT_EQ(p->server(), "vpn.test");
  const auto s = settings_from(*p);
  EXPECT_FALSE(s.reality);
  EXPECT_EQ(s.path, "/x");
  EXPECT_EQ(s.server, "vpn.test");

  // A choice the profile cannot follow falls back to the first way in.
  p = parse_profile("way = \"ws\"\n" + common() + "\n[reality]\nserver = \"a\"\nsni = \"b\"\npublic_key = \"" + key +
                    "\"\nshort_id = \"\"\n");
  ASSERT_TRUE(p) << p.error().key;
  EXPECT_EQ(p->chosen(), Way::reality);
}

TEST(Profile, WaysTheServerToldReplaceTheProfilesOwn) {
  namespace proto = roommate::core::proto;
  // A link that starts with WebSocket, on an address of its own and with a CA of this device.
  auto p = parse_profile(common() +
                         "\n[websocket]\nserver = \"203.0.113.5\"\nsni = \"vpn.test\"\npath = \"/old\"\n"
                         "ca_file = \"/ca\"\n");
  ASSERT_TRUE(p);
  proto::Ways told;
  told.reality = proto::RealityOffer{"", 8443, "site.test", key, "a1b2", false};
  told.websocket = proto::WebSocketOffer{"vpn.test", 443, "/new"};
  told.streams = true;
  EXPECT_FALSE(p->offers);
  const auto kept = learned_ways(told, *p);
  ASSERT_TRUE(kept);
  EXPECT_EQ(kept->find("token"), std::string::npos);
  EXPECT_EQ(kept->find("secret"), std::string::npos);
  ASSERT_TRUE(use_ways(*p, *kept));
  EXPECT_EQ(p->ways(), (std::vector<Way>{Way::reality, Way::websocket}));
  ASSERT_TRUE(p->offers);
  EXPECT_TRUE(p->offers->streams);
  EXPECT_FALSE(p->offers->everything);
  // Learning about REALITY does not move the user to it.
  EXPECT_EQ(p->chosen(), Way::websocket);
  EXPECT_EQ(p->websocket->path, "/new");
  EXPECT_EQ(p->websocket->server, "203.0.113.5");
  EXPECT_EQ(p->websocket->sni, "vpn.test");
  EXPECT_EQ(p->websocket->ca_file, "/ca");
  // The server gave no address for REALITY: the one in use.
  EXPECT_EQ(p->reality->server, "203.0.113.5");
  EXPECT_EQ(p->reality->port, 8443);
  EXPECT_FALSE(p->reality->shaping);
  // Told the same again: the same text, so nothing is written again.
  EXPECT_EQ(learned_ways(told, *p), kept);

  // A server that does not know its own name: the address and name in use stay.
  auto unnamed = told;
  unnamed.websocket->host.clear();
  ASSERT_TRUE(use_ways(*p, *learned_ways(unnamed, *p)));
  EXPECT_EQ(p->websocket->server, "203.0.113.5");
  EXPECT_EQ(p->websocket->sni, "vpn.test");

  // The chosen way was turned off on the server: the one it still has.
  told.websocket.reset();
  ASSERT_TRUE(use_ways(*p, *learned_ways(told, *p)));
  EXPECT_EQ(p->ways(), std::vector<Way>{Way::reality});
  EXPECT_EQ(p->chosen(), Way::reality);

  // Nothing usable: no change.
  told.reality->public_key = "short";
  EXPECT_FALSE(learned_ways(told, *p));
  EXPECT_FALSE(learned_ways(proto::Ways{}, *p));
  EXPECT_FALSE(use_ways(*p, ""));
  EXPECT_FALSE(use_ways(*p, "[reality]\nserver = \"a\"\n"));
  EXPECT_EQ(p->chosen(), Way::reality);
}

TEST(Profile, RenderedProfileReadsBack) {
  Profile p;
  RealityWay r;
  r.server = "203.0.113.5";
  r.port = 8443;
  r.sni = "site.test";
  r.public_key.fill(7);
  r.short_id = *roommate::core::reality::parse_short_id("a1b2");
  r.shaping = false;
  p.reality = r;
  WebSocketWay w;
  w.server = "vpn.test";
  w.port = 9443;
  w.sni = "front.test";
  w.path = "/x";
  w.ca_file = "/etc/ca.pem";
  w.pin = std::string(43, 'A');
  w.quic = false;
  p.websocket = w;
  p.way = Way::websocket;
  p.data_path = DataPath::packet;
  p.token = token;
  p.secret.assign(32, 9);
  p.server_dns = false;
  p.routing = Routing::full;
  p.services = {"video", "chat \"x\""};
  p.max_reconnects = 5;
  p.stats_interval_s = 60;
  p.interface = "roommate1";
  p.state_file = "/tmp/state";
  auto back = parse_profile(render_profile(p));
  ASSERT_TRUE(back) << back.error().key << "\n" << render_profile(p);
  ASSERT_TRUE(back->reality);
  ASSERT_TRUE(back->websocket);
  EXPECT_EQ(back->reality->server, r.server);
  EXPECT_EQ(back->reality->port, r.port);
  EXPECT_EQ(back->reality->sni, r.sni);
  EXPECT_EQ(back->reality->public_key, r.public_key);
  EXPECT_EQ(back->reality->short_id, r.short_id);
  EXPECT_EQ(back->reality->shaping, r.shaping);
  EXPECT_EQ(back->websocket->server, w.server);
  EXPECT_EQ(back->websocket->port, w.port);
  EXPECT_EQ(back->websocket->sni, w.sni);
  EXPECT_EQ(back->websocket->path, w.path);
  EXPECT_EQ(back->websocket->ca_file, w.ca_file);
  EXPECT_EQ(back->websocket->pin, w.pin);
  EXPECT_EQ(back->websocket->quic, w.quic);
  EXPECT_EQ(back->way, p.way);
  EXPECT_EQ(back->data_path, p.data_path);
  EXPECT_EQ(back->token, p.token);
  EXPECT_EQ(back->secret, p.secret);
  EXPECT_EQ(back->server_dns, p.server_dns);
  EXPECT_EQ(back->routing, p.routing);
  EXPECT_EQ(back->services, p.services);
  EXPECT_EQ(back->max_reconnects, p.max_reconnects);
  EXPECT_EQ(back->stats_interval_s, p.stats_interval_s);
  EXPECT_EQ(back->interface, p.interface);
  EXPECT_EQ(back->state_file, p.state_file);
}

TEST(Profile, ProblemsNameTheKey) {
  EXPECT_EQ(error_of("server = \n").problem, ProfileProblem::syntax);
  EXPECT_EQ(error_of("server = \n").line, 1u);
  auto e = error_of(common());
  EXPECT_EQ(e.key, "reality");
  EXPECT_EQ(e.problem, ProfileProblem::required);
  e = error_of(minimal() + "port = 70000\n");
  EXPECT_EQ(e.key, "websocket.port");
  EXPECT_EQ(e.problem, ProfileProblem::out_of_range);
  e = error_of(minimal() + "port = \"443\"\n");
  EXPECT_EQ(e.problem, ProfileProblem::wrong_type);
  e = error_of(minimal() + "path = \"tunnel\"\n");
  EXPECT_EQ(e.key, "websocket.path");
  EXPECT_EQ(e.problem, ProfileProblem::bad_format);
  e = error_of("token = \"short\"\nsecret = \"" + secret + "\"\n[websocket]\nserver = \"s\"\n");
  EXPECT_EQ(e.key, "token");
  EXPECT_EQ(e.problem, ProfileProblem::bad_format);
  e = error_of("services = \"video\"\n" + minimal());
  EXPECT_EQ(e.key, "services");
  e = error_of(common() + "[reality]\nserver = \"a\"\nsni = \"b\"\n");
  EXPECT_EQ(e.key, "reality.public_key");
  e = error_of(common() + "[websocket]\nserver = \"a\"\npin = \"short\"\n");
  EXPECT_EQ(e.key, "websocket.pin");
  e = error_of(common() + "[websocket]\nserver = \"a\"\nquic = \"yes\"\n");
  EXPECT_EQ(e.key, "websocket.quic");
  e = error_of("way = \"udp\"\n" + both());
  EXPECT_EQ(e.key, "way");
  EXPECT_EQ(e.problem, ProfileProblem::not_a_choice);
  e = error_of(common() + "reality = 1\n");
  EXPECT_EQ(e.key, "reality");
}
