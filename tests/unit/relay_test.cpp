#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "core/base/base64.hpp"
#include "core/dns/dns.hpp"
#include "core/io/udp.hpp"
#include "server/dns/resolver.hpp"
#include "server/platform.hpp"
#include "server/sessions/relay_users.hpp"
#include "server/settings.hpp"

using namespace roommate::core;
using namespace roommate::server;

namespace {

using Packets = std::vector<std::vector<std::uint8_t>>;

const std::string token = "abcdefghijklmnopqrstuvwxyz012-_A";

struct OneUser final : AuthProvider {
  UserRecord record{"alice", std::vector<std::uint8_t>(32, 7), true};
  std::optional<UserRecord> lookup(std::string_view t) override {
    return t == token ? std::optional(record) : std::nullopt;
  }
  bool active(std::string_view id) override { return record.enabled && id == record.user_id; }
};

std::string basic(const std::string& pair) { return "Basic " + base64::encode(crypto::bytes(pair)); }

// A DNS server on this machine that answers each question as `reply` says, and a question to it.
struct Dns {
  using Reply = std::function<Packets(const dns::Query&)>;
  std::unique_ptr<Loop> loop = std::move(*Loop::create());
  std::unique_ptr<UdpSocket> server;
  int asked = 0;
  bool ipv6 = false;

  std::optional<Ip> ask(const Reply& reply, const std::string& name = "site.test") {
    server = std::move(*UdpSocket::bind(*loop, Address::from(Endpoint{Ipv4{0x7f000001}, 0}),
                                        [&](std::span<const std::uint8_t> data, const Address& from) {
                                          ++asked;
                                          for (const auto& out : reply(*dns::parse_query(data))) {
                                            server->send(out, from);
                                          }
                                        }));
    const auto port = ntohs(reinterpret_cast<const sockaddr_in*>(server->local().get())->sin_port);
    Resolver resolver(*loop, Endpoint{Ipv4{0x7f000001}, port}, std::chrono::milliseconds(300));
    std::optional<Ip> found;
    resolver.lookup(name, ipv6, [&](std::optional<Ip> a) {
      found = a;
      loop->stop();
    });
    Timer guard(*loop);
    guard.start(std::chrono::seconds(5), [&] {
      ADD_FAILURE() << "no end";
      loop->stop();
    });
    loop->run();
    return found;
  }
};

const dns::Record good[] = {{Ipv4{0xcb007105}, 60}};
const dns::Record forged[] = {{Ipv4{0x06060606}, 60}};

}

TEST(RelayUsers, OnlyTheRightKeyOfAnEnabledUser) {
  OneUser auth;
  ServerSettings settings;
  Routing routing(settings);
  RelayUsers users(auth, routing);
  const auth::RelayServerKey key{1, 2, 3};
  const auto password = auth::relay_password(auth.record.secret, key);
  const auto* user = users.sign_in(basic(token + ":" + password), key);
  ASSERT_NE(user, nullptr);
  EXPECT_EQ(user->user_id, "alice");

  auto other_token = token;
  other_token.back() = 'B';
  const std::string bad[] = {
      "",
      "Basic",
      "Basic ",
      "Basic !!!",
      "Bearer " + password,
      basic(password),
      basic(token),
      basic(token + ":"),
      basic(token + ":" + password.substr(1)),
      basic(token + ":" + password + "A"),
      basic(other_token + ":" + password),
      basic(token + ":" + base64::encode(auth.record.secret, true)),
      basic(token + ":" + auth::relay_password(auth.record.secret, auth::RelayServerKey{})),
  };
  for (const auto& header : bad) {
    EXPECT_EQ(users.sign_in(header, key), nullptr) << header;
  }
  auth.record.enabled = false;
  EXPECT_EQ(users.sign_in(basic(token + ":" + password), key), nullptr);
}

TEST(RelayUsers, TrafficIsAddedToWhatTheUsersSessionsMoved) {
  OneUser auth;
  ServerSettings settings;
  Routing routing(settings);
  RelayUsers users(auth, routing);
  auto* user = users.sign_in(basic(token + ":" + auth::relay_password(auth.record.secret, {})), {});
  ASSERT_NE(user, nullptr);
  user->stream_up = 5;
  user->stream_down = 7;
  user->connections = 3;
  std::vector<UserTraffic> with{{"alice", 10, 20, 1}, {"bob", 1, 1, 0}};
  users.add_traffic(with);
  ASSERT_EQ(with.size(), 2u);
  EXPECT_EQ(with[0].up, 15u);
  EXPECT_EQ(with[0].down, 27u);
  EXPECT_EQ(with[0].connected, 2u);
  EXPECT_EQ(with[1].up, 1u);
  std::vector<UserTraffic> without{{"aaron", 1, 1, 0}, {"bob", 1, 1, 0}};
  users.add_traffic(without);
  ASSERT_EQ(without.size(), 3u);
  EXPECT_EQ(without[1].user_id, "alice");
  EXPECT_EQ(without[1].down, 7u);
}

TEST(Resolver, TakesOnlyTheAnswerToItsQuestion) {
  const auto answers = [](const dns::Query& q) {
    auto wrong_id = q;
    ++wrong_id.id;
    auto wrong_name = q;
    wrong_name.question.name = "other.test";
    return Packets{dns::build_answer(wrong_id, dns::Rcode::noerror, forged),
                   dns::build_answer(wrong_name, dns::Rcode::noerror, forged), std::vector<std::uint8_t>{1, 2, 3},
                   dns::build_answer(q, dns::Rcode::noerror, good)};
  };
  EXPECT_EQ(Dns{}.ask(answers), good[0].addr);
}

TEST(Resolver, NoAddressIsNoAddress) {
  EXPECT_FALSE(Dns{}.ask([](const dns::Query& q) { return Packets{dns::build_answer(q, dns::Rcode::nxdomain, {})}; }));
  EXPECT_FALSE(Dns{}.ask([](const dns::Query& q) { return Packets{dns::build_answer(q, dns::Rcode::noerror, {})}; }));
}

TEST(Resolver, AnIpv6AddressOnlyWithIpv6AndWithoutAnIpv4One) {
  const dns::Record six[] = {{*Ipv6::parse("2600::1"), 60}};
  const auto six_only = [&](const dns::Query& q) {
    return Packets{dns::build_answer(q, dns::Rcode::noerror,
                                     q.question.type == dns::type_aaaa ? std::span<const dns::Record>(six)
                                                                       : std::span<const dns::Record>())};
  };
  const auto both = [&](const dns::Query& q) {
    return Packets{dns::build_answer(q, dns::Rcode::noerror,
                                     q.question.type == dns::type_aaaa ? std::span<const dns::Record>(six)
                                                                       : std::span<const dns::Record>(good))};
  };
  EXPECT_FALSE(Dns{}.ask(six_only));
  Dns with;
  with.ipv6 = true;
  EXPECT_EQ(with.ask(six_only), six[0].addr);
  EXPECT_EQ(with.ask(both), good[0].addr);
  EXPECT_FALSE(with.ask([](const dns::Query& q) { return Packets{dns::build_answer(q, dns::Rcode::noerror, {})}; }));
}

TEST(Resolver, AsksAgainAndGivesUp) {
  Dns silent;
  EXPECT_FALSE(silent.ask([](const dns::Query&) { return Packets{}; }));
  EXPECT_EQ(silent.asked, 3);
  Dns lossy;
  EXPECT_EQ(lossy.ask([&](const dns::Query& q) {
    return lossy.asked == 1 ? Packets{} : Packets{dns::build_answer(q, dns::Rcode::noerror, good)};
  }),
            good[0].addr);
}
