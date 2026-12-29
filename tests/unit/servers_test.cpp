#include <gtest/gtest.h>

#include "client/servers/name_switch.hpp"
#include "client/servers/order.hpp"
#include "client/servers/pinned.hpp"
#include "client/servers/several_servers.hpp"
#include "client/servers/stand_ins.hpp"
#include "core/dns/dns.hpp"
#include "core/wire/packet.hpp"

using namespace roommate::core;
using namespace roommate::client;
using namespace std::chrono_literals;

namespace {

using Kind = Order::Way::Kind;

Ipv4 A(const char* s) { return *Ipv4::parse(s); }

const Order::Way direct{};
const Order::Way unreachable{Kind::unreachable, 0};
Order::Way to(std::size_t server) { return {Kind::server, server}; }

void has(Order& order, std::size_t server, std::initializer_list<const char*> names, const char* range = nullptr) {
  order.at(server).reach = Reach::up;
  order.at(server).offer.names.insert(names.begin(), names.end());
  if (range != nullptr) {
    order.at(server).offer.ranges.add(*Ipv4Prefix::parse(range));
  }
}

}

TEST(ServerOrder, ASiteOfALostServerNeverGoesDirectly) {
  Order order(2);
  has(order, 0, {"video.test"}, "203.0.113.0/24");
  has(order, 1, {"wiki.test"});
  order.at(0).reach = Reach::down;
  EXPECT_EQ(order.for_name("www.video.test"), unreachable);
  EXPECT_EQ(order.for_address(A("203.0.113.9")), unreachable);
  EXPECT_EQ(order.for_name("other.test"), direct);
  EXPECT_EQ(order.for_name("myvideo.test"), direct) << "only whole parts of a name count";
}

TEST(ServerOrder, OnlyAServerThatHasTheSiteAndMayTakesOver) {
  Order order(3);
  has(order, 0, {"chat.test"});
  has(order, 1, {"chat.test"});
  has(order, 2, {"chat.test"});
  EXPECT_EQ(order.for_name("chat.test"), to(0));
  order.at(0).reach = Reach::waiting;
  EXPECT_EQ(order.for_name("chat.test"), to(0)) << "nothing moves before an attempt has failed";
  order.at(0).reach = Reach::down;
  EXPECT_EQ(order.for_name("chat.test"), to(1));
  order.at(1).takes_over = false;
  EXPECT_EQ(order.for_name("chat.test"), to(2));
  order.at(2).reach = Reach::waiting;
  EXPECT_EQ(order.for_name("chat.test"), unreachable) << "one that is not there cannot take over";
}

TEST(ServerOrder, TheFirstOneWinsOverAMoreExactName) {
  Order order(2);
  has(order, 0, {"site.test"});
  has(order, 1, {"mail.site.test"});
  EXPECT_EQ(order.for_name("mail.site.test"), to(0));
  ASSERT_TRUE(order.arrange({1, 0}));
  EXPECT_EQ(order.for_name("mail.site.test"), to(1));
  EXPECT_EQ(order.for_name("site.test"), to(0));
}

TEST(ServerOrder, WhatIsBehindAServerWithEverythingWaitsUntilItIsDown) {
  Order order(3);
  has(order, 0, {"video.test"});
  has(order, 1, {});
  order.at(1).offer.everything = true;
  has(order, 2, {"bank.test"});
  EXPECT_EQ(order.for_name("bank.test"), to(1));
  EXPECT_TRUE(order.wanted(0) && order.wanted(1));
  EXPECT_FALSE(order.wanted(2));
  order.at(1).reach = Reach::down;
  EXPECT_TRUE(order.wanted(2));
  EXPECT_EQ(order.for_name("bank.test"), to(2));
  EXPECT_EQ(order.for_name("other.test"), unreachable) << "a server with everything has this one too";
  EXPECT_TRUE(order.covered().contains(A("192.0.2.1")));
}

TEST(ServerOrder, AnOrderNamesEveryServerOnce) {
  Order order(2);
  has(order, 0, {"site.test"});
  has(order, 1, {"site.test"});
  EXPECT_FALSE(order.arrange({}));
  EXPECT_FALSE(order.arrange({1}));
  EXPECT_FALSE(order.arrange({1, 1}));
  EXPECT_FALSE(order.arrange({1, 2}));
  EXPECT_FALSE(order.arrange({1, 0, 2}));
  EXPECT_EQ(order.for_name("site.test"), to(0));
}

TEST(ServerOrder, AServiceThatIsOffIsNotTheServers) {
  proto::CatalogReply list;
  list.services.push_back(
      {.id = "on", .name = "", .domains = {"On.test."}, .prefixes = {"203.0.113.0/24", "bad"}, .selected = true});
  list.services.push_back({.id = "off", .name = "", .domains = {"off.test", ""}, .prefixes = {}, .selected = false});
  const auto usual = offer_from(list, {});
  EXPECT_TRUE(usual.lists("on.test") && usual.covers(A("203.0.113.1")));
  EXPECT_FALSE(usual.lists("off.test") || usual.lists(""));
  const auto chosen = offer_from(list, {"off", "gone"});
  EXPECT_TRUE(chosen.lists("off.test"));
  EXPECT_FALSE(chosen.lists("on.test") || chosen.covers(A("203.0.113.1")));
}

TEST(StandIns, OneAddressOnTwoServersIsTwoSites) {
  StandIns s(*Ipv4Prefix::parse("198.18.0.0/16"), 10);
  const StandIns::There a{0, A("198.18.0.5")}, b{1, A("198.18.0.5")};
  const auto here_a = s.give(a, 1ms), here_b = s.give(b, 1ms);
  EXPECT_NE(here_a, here_b);
  EXPECT_EQ(s.give(a, 2ms), here_a);
  EXPECT_EQ(s.find(here_a, 2ms), a);
  EXPECT_EQ(s.find(here_b, 2ms), b);
  EXPECT_FALSE(s.find(StandIns::There{2, A("198.18.0.5")}, 2ms));
}

TEST(StandIns, AForgottenOneLeadsNowhereAndIsNotReusedAtOnce) {
  StandIns s(*Ipv4Prefix::parse("198.18.0.0/16"), 2);
  const auto one = s.give({0, A("192.0.2.1")}, 1ms);
  const auto two = s.give({0, A("192.0.2.2")}, 2ms);
  (void)s.find(one, 3ms);
  const auto three = s.give({0, A("192.0.2.3")}, 4ms);
  EXPECT_FALSE(s.find(two, 5ms)) << "the one not used for longest made room";
  EXPECT_TRUE(s.find(one, 5ms));
  EXPECT_NE(three, two);
  s.expire(5ms);
  EXPECT_EQ(s.size(), 1u);
  EXPECT_FALSE(s.find(three, 6ms));
}

TEST(Pinned, AnotherConversationOrAnotherServerIsNotHeld) {
  Pinned p;
  const Pinned::Key key{packet::proto_udp, 5000, 443, A("203.0.113.1")};
  p.pin(key, 1, 1ms);
  auto other = key;
  other.here = 5001;
  EXPECT_FALSE(p.find(other, 2ms));
  p.forget(0);
  EXPECT_EQ(p.find(key, 2ms), 1u);
  p.expire(3ms);
  EXPECT_FALSE(p.find(key, 4ms));
}

namespace {

struct Names {
  std::unique_ptr<Loop> loop = *Loop::create();
  Order order{2};
  bool sends = true;
  std::vector<std::vector<std::uint8_t>> out;
  struct Asked {
    std::size_t server;
    std::uint16_t port;
    std::vector<std::uint8_t> query;
  };
  std::vector<Asked> asked;
  NameSwitch names{*loop,
                   {.way = [this](std::string_view n) { return order.for_name(n); },
                    .everything = [this](std::size_t i) { return order.at(i).offer.everything; },
                    .ask =
                        [this](std::size_t i, std::uint16_t port, std::span<const std::uint8_t> q) {
                          asked.push_back({i, port, {q.begin(), q.end()}});
                          return sends;
                        },
                    .address = [](std::size_t, Ipv4) { return A("198.18.7.7"); },
                    .to_device = [this](std::span<const std::uint8_t> p) { out.emplace_back(p.begin(), p.end()); },
                    .protect = nullptr}};

  Names() {
    has(order, 0, {"site.test"});
    has(order, 1, {"wiki.test"});
  }
  void ask(const char* name, std::uint16_t type = dns::type_a) {
    const auto q = dns::build_query(7, dns::Question{name, type, dns::class_in});
    const auto pkt = packet::build_udp_v4(A("198.19.0.1"), 5353, A("198.19.0.2"), 53, q);
    names.query(*packet::udp_v4(pkt));
  }
  bool answer(std::size_t server, std::uint16_t port, const char* name, std::uint16_t id = 7) {
    const auto wire = dns::build_query(id, dns::Question{name, dns::type_a, dns::class_in});
    const std::vector<dns::Record> records{{A("198.18.0.5"), 600}};
    const auto a = dns::build_answer(*dns::parse_query(wire), dns::Rcode::noerror, records);
    const auto pkt = packet::build_udp_v4(A("10.66.0.1"), 53, A("10.66.0.2"), port, a);
    return names.answer(server, *packet::udp_v4(pkt));
  }
  std::optional<dns::Answer> last() const {
    const auto u = out.empty() ? std::nullopt : packet::udp_v4(out.back());
    return u && u->dst_port == 5353 && u->src == A("198.19.0.2") ? dns::parse_answer(u->payload) : std::nullopt;
  }
};

}

TEST(NameSwitch, OnlyTheServerThatWasAskedAnswers) {
  Names n;
  n.ask("site.test");
  ASSERT_EQ(n.asked.size(), 1u);
  EXPECT_EQ(n.asked[0].server, 0u);
  const auto port = n.asked[0].port;
  EXPECT_FALSE(n.answer(1, port, "site.test"));
  EXPECT_FALSE(n.answer(0, static_cast<std::uint16_t>(port ^ 1), "site.test"));
  EXPECT_TRUE(n.answer(0, port, "site.test", 8));
  EXPECT_TRUE(n.answer(0, port, "wiki.test"));
  EXPECT_TRUE(n.out.empty()) << "none of these is an answer to the question";
  EXPECT_TRUE(n.answer(0, port, "site.test"));
  const auto a = n.last();
  ASSERT_TRUE(a && a->records.size() == 1);
  EXPECT_EQ(a->records[0].addr, Ip(A("198.18.7.7")));
  EXPECT_LE(a->records[0].ttl, 30u);
  EXPECT_FALSE(n.answer(0, port, "site.test")) << "answered already";
}

TEST(NameSwitch, ALostServerIsAFailureAndNobodyElseIsAsked) {
  Names n;
  n.order.at(0).reach = Reach::down;
  n.ask("site.test");
  EXPECT_TRUE(n.asked.empty());
  ASSERT_TRUE(n.last());
  EXPECT_EQ(n.last()->rcode, dns::Rcode::servfail);
  n.out.clear();
  n.sends = false;
  n.ask("wiki.test");
  ASSERT_TRUE(n.last());
  EXPECT_EQ(n.last()->rcode, dns::Rcode::servfail);
}

TEST(NameSwitch, NoIpv6AddressForAServersSite) {
  Names n;
  n.ask("site.test", dns::type_aaaa);
  EXPECT_TRUE(n.asked.empty());
  ASSERT_TRUE(n.last());
  EXPECT_EQ(n.last()->rcode, dns::Rcode::noerror);
  EXPECT_TRUE(n.last()->records.empty());
}

namespace {

class NoNetwork : public NetworkSettings {
public:
  Status apply(const std::string&, const TunnelConfig&) override { return {}; }
  void revert() override {}
};
class NoFlow : public PacketFlow {
public:
  Status start(unsigned, Inbound) override { return {}; }
  void write(Packets) override {}
  void stop() override {}
  std::string name() const override { return "none"; }
};

ServerSetup setup(const char* server) {
  ServerSetup s;
  s.settings.server = server;
  s.settings.sni = "vpn.test";
  s.settings.token = std::string(32, 'a');
  s.settings.secret = std::vector<std::uint8_t>(32, 1);
  return s;
}

Platform platform() {
  Platform p;
  p.flow = std::make_shared<NoFlow>();
  p.network = std::make_shared<NoNetwork>();
  return p;
}

}

TEST(SeveralServers, SetupsThatCannotWorkAreRefused) {
  EXPECT_FALSE(SeveralServers::create({}, platform(), {}));
  std::vector<ServerSetup> many;
  for (std::size_t i = 0; i <= most_servers; ++i) {
    many.push_back(setup("127.0.0.1"));
  }
  EXPECT_FALSE(SeveralServers::create(many, platform(), {}));
  EXPECT_FALSE(SeveralServers::create({setup("127.0.0.1"), ServerSetup{}}, platform(), {}));
  EXPECT_FALSE(SeveralServers::create({setup("127.0.0.1")}, Platform{}, {}));
  EXPECT_TRUE(SeveralServers::create({setup("127.0.0.1"), setup("127.0.0.1")}, platform(), {}));
}

// Nothing listens there. The one that cannot be reached is down, nothing says "connected", and stop() ends it all.
TEST(SeveralServers, WithNoServerThereItIsNeverConnectedAndStops) {
  std::vector<ServerSetup> servers{setup("127.0.0.1"), setup("127.0.0.1")};
  servers[0].settings.port = servers[1].settings.port = 1;
  SeveralServers* all = nullptr;
  bool connected = false;
  std::set<std::size_t> lost;
  std::vector<ClientState> states;
  SeveralCallbacks cb;
  cb.on_status = [&](const StatusInfo& s) {
    states.push_back(s.state);
    connected = connected || s.state == ClientState::connected;
  };
  cb.on_server = [&](std::size_t i, const StatusInfo& s) {
    if (s.state == ClientState::reconnecting) {
      lost.insert(i);
    }
    if (lost.size() == 2) {
      all->arrange({1, 1}, {true, true});
      all->arrange({1, 0}, {true});
      all->select(9, {});
      all->stop();
    }
  };
  auto made = SeveralServers::create(std::move(servers), platform(), std::move(cb));
  ASSERT_TRUE(made);
  all = made->get();
  EXPECT_TRUE(all->run());
  EXPECT_FALSE(connected);
  EXPECT_EQ(lost.size(), 2u);
  ASSERT_FALSE(states.empty());
  EXPECT_EQ(states.back(), ClientState::stopped);
}
