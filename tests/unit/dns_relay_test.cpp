#include <gtest/gtest.h>

#include "client/dns/dns_relay.hpp"
#include "core/dns/dns.hpp"
#include "core/wire/packet.hpp"

using namespace roommate::core;
using roommate::client::chosen_names;
using roommate::client::DnsRelay;

namespace {

Ipv4 A(const char* s) { return *Ipv4::parse(s); }

const Ipv4 server_dns = A("10.66.0.1");
const Ipv4 me = A("10.66.0.2");

proto::CatalogReply catalog() {
  proto::CatalogReply c;
  c.version = "1";
  c.services.push_back({"video", "Video", {"Video.Example."}, {}, true});
  c.services.push_back({"chat", "Chat", {"chat.example"}, {}, false});
  return c;
}

struct Fixture {
  std::unique_ptr<Loop> loop = *Loop::create();
  std::vector<std::vector<std::uint8_t>> tun;
  std::vector<std::vector<std::uint8_t>> tunnel;
  bool up = true;
  DnsRelay relay{*loop,
                 DnsRelay::Hooks{nullptr, [this] { return up; },
                                 [this](std::span<const std::uint8_t> p) {
                                   tunnel.emplace_back(p.begin(), p.end());
                                   return true;
                                 },
                                 [this](std::span<const std::uint8_t> p) { tun.emplace_back(p.begin(), p.end()); }}};

  std::vector<std::uint8_t> query(const std::string& name, Ipv4 to = server_dns, std::uint16_t port = 53) {
    return packet::build_udp_v4(me, 5353, to, port,
                                dns::build_query(7, dns::Question{name, dns::type_a, dns::class_in}));
  }
};

}

TEST(DnsRelay, ChosenNamesFollowTheSelection) {
  EXPECT_FALSE(chosen_names(std::nullopt, {}));
  EXPECT_EQ(chosen_names(catalog(), {}), std::vector<std::string>{"video.example"});
  EXPECT_EQ(chosen_names(catalog(), {"chat"}), std::vector<std::string>{"chat.example"});
  EXPECT_EQ(chosen_names(catalog(), {"nope"}), std::vector<std::string>{});
}

TEST(DnsRelay, WithoutInterceptionEverythingGoesThrough) {
  Fixture f;
  f.relay.start(me, server_dns);
  EXPECT_FALSE(f.relay.intercepting());
  EXPECT_FALSE(f.relay.from_tun(f.query("video.example")));
  EXPECT_FALSE(f.relay.from_tunnel(f.query("video.example")));
}

TEST(DnsRelay, InterceptionKeepsListedNamesInTheTunnel) {
  Fixture f;
  f.relay.start(me, server_dns);
  f.relay.intercept(std::nullopt);
  f.relay.set_names(chosen_names(catalog(), {}));
  EXPECT_TRUE(f.relay.intercepting());
  EXPECT_FALSE(f.relay.from_tun(f.query("www.video.example")));
  EXPECT_FALSE(f.relay.from_tun(f.query("www.video.example", A("10.66.0.9"))));
  EXPECT_TRUE(f.relay.from_tun(f.query("www.video.example", server_dns, 5353)));
  EXPECT_TRUE(f.tun.empty());
  EXPECT_TRUE(f.relay.from_tun(f.query("use-application-dns.net")));
  ASSERT_EQ(f.tun.size(), 1u);
  auto u = packet::udp_v4(f.tun.back());
  ASSERT_TRUE(u);
  EXPECT_EQ(u->src, server_dns);
  EXPECT_EQ(u->dst, me);
  EXPECT_EQ(dns::parse_answer(u->payload)->rcode, dns::Rcode::nxdomain);
  // Another network, another resolver.
  EXPECT_TRUE(f.relay.set_system_dns(A("192.168.1.1")));
  EXPECT_FALSE(f.relay.set_system_dns(A("192.168.1.1")));
  EXPECT_TRUE(f.relay.set_system_dns(A("10.0.0.1")));
  f.relay.stop();
  EXPECT_FALSE(f.relay.set_system_dns(A("192.168.1.1")));
  EXPECT_FALSE(f.relay.intercepting());
  EXPECT_FALSE(f.relay.from_tun(f.query("use-application-dns.net")));
}
