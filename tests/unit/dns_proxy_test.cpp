#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "core/io/udp.hpp"
#include "server/dns/dns_proxy.hpp"
#include "server/settings.hpp"

using namespace roommate::core;
using namespace roommate::server;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }
Ipv4Prefix P(const char* s) { return *Ipv4Prefix::parse(s); }

Address local(std::uint16_t port) { return Address::from(Endpoint{Ipv4{0x7f000001}, port}); }

std::uint16_t port_of(const Address& a) { return ntohs(reinterpret_cast<const sockaddr_in*>(a.get())->sin_port); }

struct Fixture {
  std::unique_ptr<Loop> loop = std::move(*Loop::create());
  std::shared_ptr<const CatalogIndex> catalog;
  Selection selection;
  DnsClient client;
  std::vector<std::vector<std::uint8_t>> sent;
  std::unique_ptr<UdpSocket> upstream;
  std::unique_ptr<DnsProxy> proxy;
  bool answer = true;
  bool six = false;
  DnsProxySettings settings;

  explicit Fixture(bool with_upstream = true, unsigned timeout_ms = 2000) {
    Catalog cat;
    cat.version = "1";
    cat.services.push_back({"video", "Video", {"video.example"}, {P("10.1.0.0/16")}, false, true});
    catalog = std::make_shared<const CatalogIndex>(CatalogIndex::build(&cat));
    catalog->choose(selection, {"video"});
    client = DnsClient{{1}, "alice", A("10.66.0.2"), &selection};
    settings.gateway = A("10.66.0.1");
    settings.fake_range = P("198.18.0.0/15");
    settings.timeout_ms = timeout_ms;
    if (with_upstream) {
      upstream =
          std::move(*UdpSocket::bind(*loop, local(0), [this](std::span<const std::uint8_t> data, const Address& from) {
            auto q = dns::parse_query(data);
            if (!answer || !q) {
              return;
            }
            if (q->question.type == dns::type_aaaa) {
              const dns::Record records[] = {{*Ipv6::parse("2600::1"), 60}};
              upstream->send(dns::build_answer(*q, dns::Rcode::noerror, records), from);
              return;
            }
            const dns::Record records[] = {{A("10.1.2.3"), 600}, {A("203.0.113.5"), 60}, {A("192.0.2.7"), 60}};
            upstream->send(dns::build_answer(*q, dns::Rcode::noerror, records), from);
          }));
      settings.upstream = A("127.0.0.1");
      settings.upstream_port = port_of(upstream->local());
    }
    make();
  }

  void make() {
    settings.fake_range6 = six ? std::optional(fake_range6) : std::nullopt;
    proxy = std::make_unique<DnsProxy>(
        *loop, settings,
        [this](const auth::SessionId& id) { return id == client.id ? std::optional<DnsClient>(client) : std::nullopt; },
        [this](Ipv4 to, std::span<const std::uint8_t> pkt) {
          EXPECT_EQ(to, client.ip);
          sent.emplace_back(pkt.begin(), pkt.end());
          loop->stop();
        });
  }

  void ask(const std::string& name, std::uint16_t type = dns::type_a) {
    const auto query = dns::build_query(0x1234, dns::Question{name, type, dns::class_in});
    proxy->query(client, packet::Udp4{client.ip, A("10.66.0.1"), 5353, 53, query});
  }

  void wait() {
    Timer guard(*loop);
    guard.start(std::chrono::seconds(5), [this] { loop->stop(); });
    loop->run();
  }

  dns::Answer reply(std::size_t i = 0) {
    EXPECT_GT(sent.size(), i);
    auto u = packet::udp_v4(sent.at(i));
    EXPECT_TRUE(u);
    EXPECT_EQ(u->src, A("10.66.0.1"));
    EXPECT_EQ(u->src_port, 53);
    EXPECT_EQ(u->dst_port, 5353);
    auto a = dns::parse_answer(u->payload);
    EXPECT_TRUE(a);
    EXPECT_EQ(a->id, 0x1234);
    return *a;
  }
};

}

TEST(DnsProxy, NamesOutsideTheSelectionAreRefused) {
  Fixture f;
  f.ask("other.example");
  EXPECT_EQ(f.reply().rcode, dns::Rcode::refused);
  f.ask("www.video.example", dns::type_aaaa);
  const auto empty = f.reply(1);
  EXPECT_EQ(empty.rcode, dns::Rcode::noerror);
  EXPECT_TRUE(empty.records.empty());
  EXPECT_EQ(f.proxy->counters().queries.get(), 2u);
  EXPECT_EQ(f.proxy->counters().refused.get(), 1u);
}

TEST(DnsProxy, Ipv6AddressesOnlyForClientsThatHaveIpv6) {
  Fixture f;
  f.six = true;
  f.make();
  f.ask("video.example", dns::type_aaaa);
  EXPECT_TRUE(f.reply().records.empty()) << "a client without IPv6 would wait for a site it cannot reach";
  f.client.ipv6 = true;
  f.ask("video.example", dns::type_aaaa);
  while (f.sent.size() < 2 && !::testing::Test::HasFailure()) {
    f.wait();  // the first answer stopped the loop before it ran
  }
  const auto a = f.reply(1);
  ASSERT_EQ(a.records.size(), 1u);
  ASSERT_TRUE(a.records[0].addr.is_v6());
  EXPECT_TRUE(fake_range6.contains(a.records[0].addr.v6()));
  EXPECT_EQ(f.proxy->real_for("alice", a.records[0].addr)->real, Ip(*Ipv6::parse("2600::1")));
  f.ask("other.example", dns::type_aaaa);
  EXPECT_EQ(f.reply(2).rcode, dns::Rcode::refused);
}

TEST(DnsProxy, AnswersOutsideTheListGetFakeAddresses) {
  Fixture f;
  f.ask("www.video.example");
  f.wait();
  const auto a = f.reply();
  EXPECT_EQ(a.rcode, dns::Rcode::noerror);
  ASSERT_EQ(a.records.size(), 3u);
  EXPECT_EQ(a.records[0].addr, A("10.1.2.3"));
  EXPECT_EQ(a.records[0].ttl, 300u);
  EXPECT_TRUE(P("198.18.0.0/15").contains(a.records[1].addr.v4()));
  EXPECT_TRUE(P("198.18.0.0/15").contains(a.records[2].addr.v4()));
  auto hit = f.proxy->real_for("alice", a.records[1].addr);
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->real, A("203.0.113.5"));
  EXPECT_EQ(*hit->service, "video");
  EXPECT_EQ(f.proxy->fake_for("alice", A("203.0.113.5")), a.records[1].addr);
  EXPECT_FALSE(f.proxy->real_for("bob", a.records[1].addr));
  EXPECT_TRUE(f.proxy->has_fakes());
  EXPECT_EQ(f.proxy->counters().fake_ips.get(), 2u);
}

TEST(DnsProxy, NoUpstreamOrNoAnswerIsAServerFailure) {
  Fixture none(false);
  none.ask("video.example");
  EXPECT_EQ(none.reply().rcode, dns::Rcode::servfail);
  Fixture silent(true, 50);
  silent.answer = false;
  silent.ask("video.example");
  silent.wait();
  EXPECT_EQ(silent.reply().rcode, dns::Rcode::servfail);
  EXPECT_EQ(silent.proxy->counters().failed.get(), 1u);
}

TEST(DnsProxy, RepliesForAGoneSessionAreDropped) {
  Fixture f(true, 50);
  f.answer = false;
  f.ask("video.example");
  f.client.id = {2};
  Timer t(*f.loop);
  t.start(std::chrono::milliseconds(200), [&] { f.loop->stop(); });
  f.loop->run();
  EXPECT_TRUE(f.sent.empty());
}
