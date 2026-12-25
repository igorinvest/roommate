#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "client/dns/dns_intercept.hpp"
#include "core/dns/dns.hpp"
#include "core/wire/packet.hpp"
#include "core/io/udp.hpp"

using namespace roommate::core;
using roommate::client::DnsIntercept;
using namespace std::chrono_literals;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }

const Ipv4 gateway = A("10.66.0.1");
const Ipv4 me = A("10.66.0.2");

struct Fixture {
  std::unique_ptr<Loop> loop = *Loop::create();
  std::vector<std::vector<std::uint8_t>> out;
  int protected_fds = 0;
  DnsIntercept dns{*loop, [this](int) { ++protected_fds; },
                   [this](std::span<const std::uint8_t> p) { out.emplace_back(p.begin(), p.end()); }};

  DnsIntercept::Verdict ask(const std::string& name, bool up, std::uint16_t id = 7) {
    wire = dns::build_query(id, dns::Question{name, dns::type_a, dns::class_in});
    pkt = packet::build_udp_v4(me, 5353, gateway, 53, wire);
    return dns.on_query(*packet::udp_v4(pkt), up);
  }

  std::optional<dns::Answer> last() {
    if (out.empty()) {
      return std::nullopt;
    }
    auto u = packet::udp_v4(out.back());
    if (!u || u->src != gateway || u->src_port != 53 || u->dst != me || u->dst_port != 5353) {
      return std::nullopt;
    }
    return dns::parse_answer(u->payload);
  }

  bool spin(const std::function<bool()>& pred) {
    Timer guard(*loop);
    guard.start(10ms, 10ms, [] {});
    const auto end = loop->now() + 3000ms;
    while (!pred()) {
      if (loop->now() > end) {
        return false;
      }
      loop->run_once();
    }
    return true;
  }

  std::vector<std::uint8_t> wire;
  std::vector<std::uint8_t> pkt;
};

}

TEST(DnsIntercept, CanaryGetsNxdomainLocally) {
  Fixture f;
  f.dns.set_names(std::vector<std::string>{"site.test"});
  EXPECT_EQ(f.ask("use-application-dns.net", true), DnsIntercept::Verdict::handled);
  auto a = f.last();
  ASSERT_TRUE(a);
  EXPECT_EQ(a->rcode, dns::Rcode::nxdomain);
}

TEST(DnsIntercept, UnknownSelectionFailsClosed) {
  Fixture f;
  f.dns.set_upstream(Endpoint{A("127.0.0.1"), 9});
  EXPECT_EQ(f.ask("anything.test", true), DnsIntercept::Verdict::handled);
  auto a = f.last();
  ASSERT_TRUE(a);
  EXPECT_EQ(a->rcode, dns::Rcode::servfail);
  EXPECT_EQ(f.dns.pending(), 0u);
}

TEST(DnsIntercept, SelectedNameGoesThroughTunnelOnlyWhenUp) {
  Fixture f;
  f.dns.set_upstream(Endpoint{A("127.0.0.1"), 9});
  f.dns.set_names(std::vector<std::string>{"site.test"});
  EXPECT_EQ(f.ask("www.SITE.test", true), DnsIntercept::Verdict::tunnel);
  EXPECT_TRUE(f.out.empty());
  EXPECT_EQ(f.ask("site.test", false), DnsIntercept::Verdict::handled);
  auto a = f.last();
  ASSERT_TRUE(a);
  EXPECT_EQ(a->rcode, dns::Rcode::servfail);
  EXPECT_EQ(f.dns.pending(), 0u);
  EXPECT_EQ(f.protected_fds, 0);
}

TEST(DnsIntercept, OtherNamesGoToOriginalResolver) {
  Fixture f;
  std::vector<std::uint8_t> seen;
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(0x7f000001);
  std::unique_ptr<UdpSocket> server;
  server = *UdpSocket::bind(*f.loop, Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)),
                            [&](std::span<const std::uint8_t> d, const Address& from) {
                              seen.assign(d.begin(), d.end());
                              auto q = dns::parse_query(d);
                              const dns::Record r{A("203.0.113.10"), 30};
                              auto ans = dns::build_answer(*q, dns::Rcode::noerror, std::span(&r, 1));
                              server->send(ans, from);
                            });
  const auto port = ntohs(reinterpret_cast<const sockaddr_in*>(server->local().get())->sin_port);
  f.dns.set_upstream(Endpoint{A("127.0.0.1"), port});
  f.dns.set_names(std::vector<std::string>{"site.test"});
  EXPECT_EQ(f.ask("other.test", true, 0x5151), DnsIntercept::Verdict::handled);
  ASSERT_TRUE(f.spin([&] { return !f.out.empty(); }));
  EXPECT_EQ(seen, f.wire);
  auto a = f.last();
  ASSERT_TRUE(a);
  EXPECT_EQ(a->id, 0x5151);
  ASSERT_EQ(a->records.size(), 1u);
  EXPECT_EQ(a->records[0].addr, A("203.0.113.10"));
  EXPECT_EQ(f.protected_fds, 1);
  EXPECT_EQ(f.dns.stats().forwarded, 1u);
  EXPECT_TRUE(f.spin([&] { return f.dns.pending() == 0; }));
}
