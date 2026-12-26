#include <gtest/gtest.h>

#include <unistd.h>

#include <filesystem>

#include "client/profile/profile.hpp"
#include "commands/users_cli.hpp"
#include "config/config.hpp"
#include "config/toml_edit.hpp"
#include "core/base/pin.hpp"
#include "fs.hpp"
#include "machine/certificate.hpp"
#include "machine/relay.hpp"
#include "templates.hpp"

using namespace roommated;

namespace {

const std::string base = "[tunnel]\npool = \"10.66.0.0/24\"\n";
const std::string ws_on = "[websocket]\nlisten = \"unix:/run/x.sock\"\n";
const std::string reality_on =
    "[reality]\ntarget = \"a.test:443\"\nserver_names = [\"A.test\"]\n"
    "private_key = \"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\nshort_ids = [\"aa\"]\n";

std::string where(const std::string& text) {
  auto c = parse_config(text, "s");
  return c ? std::string("(ok)") : c.error().where;
}

}

TEST(ServerConfig, TemplateNeedsOnlyAWebsiteForReality) {
  const auto c = parse_config(server_template, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_TRUE(c->unknown.empty());
  EXPECT_TRUE(c->server.websocket && c->server.quic && !c->server.reality);
  // There is no website to pretend to be until someone picks one.
  auto with_reality = TomlText(server_template);
  with_reality.set("reality", "enabled", "true");
  EXPECT_EQ(where(with_reality.text()), "reality.target");
}

TEST(ServerConfig, EnabledSwitchesSections) {
  EXPECT_EQ(where(base), "server");
  auto c = parse_config(base + ws_on, "s");
  ASSERT_TRUE(c);
  EXPECT_TRUE(c->server.websocket);
  EXPECT_FALSE(c->server.reality);
  EXPECT_EQ(c->server.websocket->unix_path, "/run/x.sock");
  EXPECT_EQ(where(base + "[websocket]\nenabled = \"yes\"\n"), "websocket.enabled");
  c = parse_config(base + "[websocket]\ndomain = \"VPN.test\"\n[reality]\nenabled = false\nprivate_key = \"\"\n", "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_FALSE(c->server.reality);
  EXPECT_EQ(c->domain, "vpn.test");
  EXPECT_EQ(where(base + "[quic]\nlisten = \"0.0.0.0:443\"\n"), "server");
  EXPECT_EQ(where(base + "[websocket]\n[quic]\nenabled = true\n"), "quic.listen");
  EXPECT_EQ(where(base + reality_on + "[quic]\nlisten = \"0.0.0.0:443\"\n"), "quic");
}

TEST(ServerConfig, EachKeyNamesItselfWhenWrong) {
  const std::pair<std::string, std::string> cases[] = {
      {"[tunnel]\npool = \"10.66.0.0/31\"\n" + ws_on, "tunnel.pool"},
      {"[tunnel]\n" + ws_on, "tunnel.pool"},
      {base + "mtu = 100\n" + ws_on, "tunnel.mtu"},
      {base + "mtu = \"1280\"\n" + ws_on, "tunnel.mtu"},
      {base + "dns = [\"1.1.1\"]\n" + ws_on, "tunnel.dns"},
      {base + "interface = \"a-very-long-interface-name\"\n" + ws_on, "tunnel.interface"},
      {base + "max_streams = 0\n" + ws_on, "tunnel.max_streams"},
      {base + "max_devices = 0\n" + ws_on, "tunnel.max_devices"},
      {base + "blocked_ports = [0]\n" + ws_on, "tunnel.blocked_ports"},
      {base + "allowed_ports = []\n" + ws_on, "tunnel.allowed_ports"},
      {base + "allowed_ports = [443]\n" + ws_on, "tunnel.allowed_ports"},
      {base + "allowed_ports = [\"0-80\"]\n" + ws_on, "tunnel.allowed_ports"},
      {base + "allowed_ports = [\"90-80\"]\n" + ws_on, "tunnel.allowed_ports"},
      {base + "allowed_ports = [\"80-\"]\n" + ws_on, "tunnel.allowed_ports"},
      {base + "allowed_ports = [\"65536\"]\n" + ws_on, "tunnel.allowed_ports"},
      {base + "[websocket]\nlisten = \"unix:relative\"\n", "websocket.listen"},
      {base + "[websocket]\npath = \"no-slash\"\n", "websocket.path"},
      {base + "[websocket]\ndomain = \"under_score.test\"\n", "websocket.domain"},
      {base + "[websocket]\ncert = \"c\"\n", "websocket.certificate"},
      {base + "[websocket]\ncertificate = \"files\"\ncert = \"c\"\n", "websocket.key"},
      {base + "[websocket]\ncertificate = \"some\"\n", "websocket.certificate"},
      {base + "[websocket]\ncertificate = \"web-server\"\nkey = \"k\"\n[quic]\nlisten = \"0.0.0.0:443\"\n",
       "websocket.cert"},
      {base + "[websocket]\ncongestion = \"reno\"\n", "websocket.congestion"},
      {base + "[reality]\nserver_names = [\"a.test\"]\n", "reality.target"},
      {base + "[reality]\ntarget = \"127.0.0.1:443\"\nprivate_key = "
              "\"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\nshort_ids = [\"aa\"]\n",
       "reality.server_names"},
      {base + reality_on + "max_time_diff_s = 5\n", "reality.max_time_diff_s"},
      {base + "[reality]\ntarget = \"a.test:99999\"\n", "reality.target"},
      {base + ws_on + "[routing]\nmode = \"some\"\n", "routing.mode"},
      {base + ws_on + "[routing]\nresolver = \"x\"\n", "routing.resolver"},
      {base + ws_on + "[routing]\nfake_range = \"10.0.0.0/30\"\n", "routing.fake_range"},
      {base + ws_on + "[routing]\nripe_url = \"http://x\"\n", "routing.ripe_url"},
      {base + ws_on + "[routing]\nlists_url = \"http://x\"\n", "routing.lists_url"},
      {base + ws_on + "[log]\nlevel = \"loud\"\n", "log.level"},
      {base + ws_on + "[log]\nformat = \"json\"\n", "log.format"},
      {base + ws_on + "[log]\nstats_interval_s = -1\n", "log.stats_interval_s"},
  };
  for (const auto& [text, key] : cases) {
    EXPECT_EQ(where(text), key) << text;
  }
}

TEST(ServerConfig, CrossChecksNameTheSetting) {
  EXPECT_EQ(where("[tunnel]\npool = \"10.66.0.0/24\"\n[websocket]\ncertificate = \"roommate\"\n" + reality_on),
            "websocket.address");
  EXPECT_EQ(where("[tunnel]\npool = \"198.18.0.0/24\"\n" + ws_on), "routing.fake_range");
  EXPECT_EQ(where(base + ws_on + "[routing]\nfake_range = \"10.0.0.0/8\"\n"), "routing.fake_range");
  EXPECT_EQ(where(base + ws_on + "[routing]\ncatalog = \"\"\n"), "routing.catalog");
  EXPECT_EQ(where(base + ws_on + "[routing]\nmode = \"full\"\ncatalog = \"\"\n"), "(ok)");
}

TEST(ServerConfig, RelayUsesTheServersHttpsPortAndCertificate) {
  const std::string on = "[relay]\nenabled = true\n";
  const std::string files = "certificate = \"files\"\ncert = \"/c\"\nkey = \"/k\"\ndomain = \"vpn.test\"\n";
  // Off unless it is turned on, also when its section is there.
  auto c = parse_config(base + ws_on + "[relay]\n", "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_FALSE(c->server.relay);
  c = parse_config(base + "[websocket]\naddress = \"0.0.0.0:8443\"\n" + files + on, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_EQ(c->server.relay->listen, c->server.websocket->listen);
  EXPECT_EQ(c->server.relay->tls, *c->server.websocket->tls);
  // With WebSocket off its section still says where and with what.
  c = parse_config(base + reality_on + "[websocket]\nenabled = false\naddress = \"0.0.0.0:8443\"\n" + files + on, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_FALSE(c->server.websocket);
  EXPECT_EQ(c->server.relay->listen.port, 8443);
  EXPECT_EQ(c->server.relay->tls.cert_file, "/c");
  EXPECT_EQ(c->domain, "vpn.test");
  // Behind a web server: the copy of the website's certificate, on a port of the server's own.
  c = parse_config(base + ws_on + on, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_TRUE(uses_website_certificate(*c));
  EXPECT_FALSE(c->server.websocket->tls);

  EXPECT_EQ(where(base + reality_on + on), "websocket.address");
  EXPECT_EQ(where(base + on), "server");
  EXPECT_EQ(where(base + ws_on + "certificate = \"web-server\"\ncert = \"/c\"\n" + on), "websocket.key");
  EXPECT_EQ(where(base + ws_on + "[relay]\nenabled = 1\n"), "relay.enabled");
}

TEST(ServerConfig, RelayNeedsADomainAndAPublicCertificate) {
  const auto dir = std::filesystem::temp_directory_path() / ("roommate-relay-" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);
  const auto own = (dir / "certificate.pem").string();
  const auto with = [&](const std::string& websocket, const std::string& dns = "dns = [\"1.1.1.1\"]\n") {
    auto c = parse_config(
        base + dns + "[websocket]\n" + websocket + "[relay]\nenabled = true\n[server]\ncertificate = \"" + own + "\"\n",
        "s");
    EXPECT_TRUE(c) << c.error().text();
    const auto problem = relay_problem(*c);
    return problem ? (problem->where.empty() ? problem->file : problem->where) : std::string("(none)");
  };
  EXPECT_EQ(with("certificate = \"roommate\"\n"), "websocket.domain");
  EXPECT_EQ(with("certificate = \"roommate\"\ndomain = \"vpn.test\"\n"), "websocket.certificate");
  EXPECT_EQ(with("certificate = \"roommate\"\ndomain = \"vpn.test\"\n", ""), "tunnel.dns");
  const auto file = (dir / "self.pem").string();
  const auto files = "certificate = \"files\"\ncert = \"" + file + "\"\nkey = \"" + file + "\"\n";
  EXPECT_EQ(with(files + "domain = \"vpn.test\"\n"), file);
  ASSERT_FALSE(make_own_certificate(file, "vpn.test"));
  EXPECT_EQ(with(files + "domain = \"vpn.test\"\n"), file);
  std::filesystem::remove_all(dir);
}

// `config keys` and the app show a default for each setting: writing it into the file changes nothing.
TEST(ServerConfig, DefaultsAreTheOnesShown) {
  const std::string text = base + "[websocket]\n[quic]\nlisten = \"0.0.0.0:443\"\n" + reality_on;
  const auto unset = parse_config(text, "s");
  ASSERT_TRUE(unset) << unset.error().text();
  int checked = 0;
  for (const auto& k : config_keys()) {
    if (k.fallback.empty()) {
      continue;
    }
    const auto name = std::string(k.section) + "." + std::string(k.name);
    std::string value(k.fallback);
    if (k.kind == SettingKind::text) {
      value = "\"" + value + "\"";
    } else if (k.kind == SettingKind::integers) {
      value = "[" + value + "]";
    } else if (k.kind == SettingKind::texts) {
      for (std::size_t at = 0; (at = value.find(", ", at)) != std::string::npos; at += 4) {
        value.replace(at, 2, "\", \"");
      }
      value = "[\"" + value + "\"]";
    }
    auto with = TomlText(text);
    with.set(std::string(k.section), std::string(k.name), value);
    const auto set = parse_config(with.text(), "s");
    ASSERT_TRUE(set) << name << ": " << set.error().text();
    EXPECT_TRUE(*set == *unset) << name << " is not " << k.fallback << " when it is not set";
    ++checked;
  }
  EXPECT_GT(checked, 25);
}

TEST(ServerConfig, SiteNameFollowsTheTarget) {
  const auto c =
      parse_config(base +
                       "[reality]\ntarget = \"WWW.site.test\"\nserver_names = []\n"
                       "private_key = \"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\nshort_ids = [\"aa\"]\n",
                   "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_EQ(c->server.reality->target_port, 443);
  EXPECT_EQ(c->server.reality->server_names, std::vector<std::string>{"www.site.test"});
}

TEST(ServerConfig, ValuesReachTheServerSettings) {
  auto c = parse_config(base +
                            "mtu = 1400\ndns = [\"9.9.9.9\"]\nstreams = false\nblocked_ports = "
                            "[26]\nonly_allowed_ports = true\nallowed_ports = [\"22\", \"5228-5230\"]\n" +
                            "[websocket]\ncertificate = \"files\"\naddress = \"0.0.0.0:8443\"\npath = \"/p\"\ncert = "
                            "\"/c\"\nkey = \"/k\"\n"
                            "congestion = \"system\"\n[quic]\nlisten = \"0.0.0.0:443\"\n"
                            "public_port = 8443\n" +
                            reality_on + "listen = \"0.0.0.0:9443\"\nshaping = \"off\"\n[routing]\nmode = \"full\"\n",
                        "s");
  ASSERT_TRUE(c) << c.error().text();
  const auto& s = c->server;
  EXPECT_EQ(s.mtu, 1400u);
  ASSERT_EQ(s.dns.size(), 1u);
  EXPECT_EQ(s.dns[0].str(), "9.9.9.9");
  EXPECT_FALSE(s.streams.enabled);
  EXPECT_EQ(s.ports.blocked, std::vector<std::uint16_t>{26});
  EXPECT_TRUE(s.ports.only_allowed);
  EXPECT_EQ(s.ports.allowed, (std::vector<roommate::server::PortRange>{{22, 22}, {5228, 5230}}));
  ASSERT_TRUE(s.websocket && s.websocket->tls);
  EXPECT_EQ(s.websocket->listen.str(), "0.0.0.0:8443");
  EXPECT_EQ(s.websocket->path, "/p");
  EXPECT_EQ(s.websocket->tls->cert_file, "/c");
  EXPECT_EQ(s.websocket->congestion, "");
  ASSERT_TRUE(s.quic);
  ASSERT_EQ(s.quic->advertise.size(), 1u);
  EXPECT_EQ(s.quic->advertise[0].port, 8443);
  ASSERT_TRUE(s.reality);
  EXPECT_EQ(s.reality->listen.port, 9443);
  EXPECT_EQ(s.reality->server_names, std::vector<std::string>{"a.test"});
  EXPECT_FALSE(c->reality_shaping);
  EXPECT_FALSE(c->listed());
  EXPECT_EQ(s.tun_name, "roommated0");

  c = parse_config(base + "blocked_ports = []\n" + ws_on, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_TRUE(c->server.ports.blocked.empty());
}

TEST(ServerConfig, UnknownSettingsAreListed) {
  auto c = parse_config(base + "mut = 1400\n" + ws_on + "[logs]\nlevel = \"info\"\n", "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_EQ(c->unknown, (std::vector<std::string>{"logs", "tunnel.mut"}));
}

TEST(ServerConfig, SyntaxErrorsGiveTheLine) {
  auto c = parse_config("[tunnel]\npool = \n", "s");
  ASSERT_FALSE(c);
  EXPECT_EQ(c.error().where, "line 2");
}

TEST(ServerConfig, Ipv6IsOffUntilAskedForAndNeedsItsSmallestPacket) {
  const auto off = parse_config(base + ws_on, "s");
  ASSERT_TRUE(off);
  EXPECT_FALSE(off->server.ipv6);
  const auto on = parse_config(base + "ipv6 = true\n" + ws_on, "s");
  ASSERT_TRUE(on) << on.error().text();
  EXPECT_TRUE(on->server.ipv6);
  EXPECT_FALSE(parse_config(base + "ipv6 = \"yes\"\n" + ws_on, "s"));
  const auto small = parse_config(base + "ipv6 = true\nmtu = 1279\n" + ws_on, "s");
  ASSERT_FALSE(small);
  EXPECT_NE(small.error().text().find("tunnel.mtu"), std::string::npos) << small.error().text();
  EXPECT_TRUE(parse_config(base + "mtu = 1279\n" + ws_on, "s"));
}

TEST(ServerConfig, KeyTableIsComplete) {
  EXPECT_NE(find_key("tunnel.pool"), nullptr);
  EXPECT_NE(find_key("quic.public_port"), nullptr);
  EXPECT_EQ(find_key("tunnel.nope"), nullptr);
  EXPECT_EQ(find_key("tunnelpool"), nullptr);
  for (const auto& k : config_keys()) {
    EXPECT_FALSE(k.help.empty()) << k.section << "." << k.name;
  }
  TomlText t(server_template);
  for (const char* sec : {"tunnel", "reality", "websocket", "quic", "relay", "routing", "server", "log"}) {
    for (const auto& k : t.keys(sec)) {
      EXPECT_NE(find_key(std::string(sec) + "." + k), nullptr) << sec << "." << k;
    }
  }
}

TEST(ServerConfig, ClientConfigFollowsTheChosenWay) {
  auto c = parse_config(
      "[tunnel]\npool = \"10.66.0.0/24\"\n[websocket]\ncertificate = \"files\"\naddress = \"0.0.0.0:8443\"\ncert = "
      "\"c\"\n"
      "key = \"k\"\ndomain = \"vpn.test\"\npath = \"/p\"\n",
      "s");
  ASSERT_TRUE(c) << c.error().text();
  const auto u = make_user("alice");
  auto ws = client_config(*c, u, "");
  ASSERT_TRUE(ws) << ws.error().text();
  EXPECT_NE(ws->find("server = \"vpn.test\"\n"), std::string::npos);
  EXPECT_NE(ws->find("port = 8443\n"), std::string::npos);
  EXPECT_NE(ws->find("path = \"/p\"\n"), std::string::npos);
  auto reality = client_config(*c, u, "", Via::reality);
  ASSERT_FALSE(reality);
  EXPECT_NE(reality.error().what.find("[reality]"), std::string::npos);
  auto odd = client_config(*c, u, "a\"b");
  ASSERT_TRUE(odd);
  EXPECT_NE(odd->find("server = \"a\\\"b\""), std::string::npos);
}

TEST(ServerConfig, ACustomCertificateNeedsNoDomainAndItsFingerprintGoesIntoLinks) {
  const auto dir = std::filesystem::temp_directory_path() / ("own_cert_" + make_user("x").tokens.front());
  const auto own = dir / "certificate.pem";
  const std::string text = "[tunnel]\npool = \"10.66.0.0/24\"\n[server]\ncertificate = \"" + own.string() +
                           "\"\n[websocket]\ncertificate = \"roommate\"\naddress = \"0.0.0.0:8443\"\npath = \"/p\"\n"
                           "[quic]\nlisten = \"0.0.0.0:8443\"\n";
  auto c = parse_config(text, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_EQ(c->server.websocket->tls->cert_file, own.string());
  EXPECT_EQ(c->server.quic->cert_file, own.string());
  const auto problem = prepare_certificates(*c);
  ASSERT_FALSE(problem) << problem->text();
  ASSERT_TRUE(roommate::core::valid_pin(c->websocket_pin));
  EXPECT_EQ(c->server.quic->pin, c->websocket_pin);
  EXPECT_EQ(std::filesystem::status(own).permissions(),
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);

  const auto link = client_config(*c, make_user("alice"), "203.0.113.5");
  ASSERT_TRUE(link) << link.error().text();
  auto p = roommate::client::parse_profile(*link);
  ASSERT_TRUE(p);
  EXPECT_EQ(p->websocket->server, "203.0.113.5");
  EXPECT_EQ(p->websocket->port, 8443);
  EXPECT_EQ(p->websocket->pin, c->websocket_pin);
  EXPECT_EQ(offered_ways(*c).websocket->pin, c->websocket_pin);

  // Later starts and commands keep the certificate, so links stay valid.
  auto again = parse_config(text, "s");
  ASSERT_TRUE(again);
  ASSERT_FALSE(prepare_certificates(*again));
  EXPECT_EQ(again->websocket_pin, c->websocket_pin);

  // Behind a web server QUIC takes the website's certificate, and there is an error while there is none.
  auto front = parse_config("[tunnel]\npool = \"10.66.0.0/24\"\n[server]\ncertificate = \"" + own.string() + "\"\n" +
                                ws_on + "domain = \"vpn.test\"\n[quic]\nlisten = \"0.0.0.0:443\"\n",
                            "s");
  ASSERT_TRUE(front) << front.error().text();
  EXPECT_TRUE(uses_website_certificate(*front));
  EXPECT_TRUE(prepare_certificates(*front));
  WebsiteSources from{dir / "le", dir / "caddy", false};
  const auto missing = copy_website_certificate(*front, nullptr, from);
  ASSERT_TRUE(missing);
  EXPECT_EQ(missing->where, "quic.enabled");
  // Caddy's layout: ISSUER/NAME/NAME.crt and .key.
  const auto site = dir / "caddy" / "issuer" / "vpn.test";
  std::filesystem::create_directories(site);
  ASSERT_FALSE(make_own_certificate(site / "vpn.test.crt", "vpn.test"));
  std::filesystem::copy_file(site / "vpn.test.crt", site / "vpn.test.key");
  bool changed = false;
  ASSERT_FALSE(copy_website_certificate(*front, &changed, from));
  EXPECT_TRUE(changed);
  changed = false;
  ASSERT_FALSE(copy_website_certificate(*front, &changed, from));
  EXPECT_FALSE(changed);
  ASSERT_FALSE(prepare_certificates(*front));
  EXPECT_EQ(front->websocket_pin, "");
  EXPECT_TRUE(roommate::core::valid_pin(front->server.quic->pin));
  EXPECT_FALSE(find_website_certificate("other.test", from));
  const auto shown = describe_certificate(*front, from);
  EXPECT_EQ(shown.problem, "");
  EXPECT_EQ(shown.source, "Caddy");
  EXPECT_EQ(shown.names, std::vector<std::string>{"vpn.test"});
  EXPECT_FALSE(shown.trusted);
  EXPECT_GT(shown.until, std::time(nullptr));
  EXPECT_NE(describe_certificate(*front, {dir / "le", dir / "none", false}).problem, "");
  EXPECT_EQ(describe_certificate(*c).source, "Roommate");

  const auto pem = roommate::app::read_file(own);
  ASSERT_TRUE(pem);
  EXPECT_EQ(check_uploaded(*pem), "");
  EXPECT_NE(check_uploaded(pem->substr(pem->find("-----BEGIN CERT"))), "");
  std::filesystem::remove_all(dir);
}

TEST(ServerConfig, OfferedWaysAreTheOnesThatAreOn) {
  const std::string ws =
      "[tunnel]\npool = \"10.66.0.0/24\"\n[websocket]\nlisten = \"127.0.0.1:8080\"\n"
      "domain = \"vpn.test\"\npath = \"/p\"\n";
  auto c = parse_config(ws, "s");
  ASSERT_TRUE(c) << c.error().text();
  auto w = offered_ways(*c);
  EXPECT_FALSE(w.reality);
  ASSERT_TRUE(w.websocket);
  EXPECT_EQ(w.websocket->host, "vpn.test");
  EXPECT_EQ(w.websocket->port, 443);
  EXPECT_EQ(w.websocket->path, "/p");

  // On, but behind a web server without a name: nobody can use it.
  c = parse_config(base + "[websocket]\nlisten = \"127.0.0.1:8080\"\n" + reality_on, "s");
  ASSERT_TRUE(c) << c.error().text();
  EXPECT_FALSE(offered_ways(*c).websocket);

  c = parse_config(ws + reality_on, "s");
  ASSERT_TRUE(c) << c.error().text();
  w = offered_ways(*c);
  ASSERT_TRUE(w.reality && w.websocket);
  EXPECT_EQ(w.reality->sni, c->server.reality->server_names.front());
  // The link starts with one of them, and what it lacks is learned.
  const auto text = client_config(*c, make_user("alice"), "203.0.113.5");
  ASSERT_TRUE(text);
  EXPECT_EQ(text->find("[websocket]"), std::string::npos);
  auto p = roommate::client::parse_profile(*text);
  ASSERT_TRUE(p);
  const auto kept = roommate::client::learned_ways(w, *p);
  ASSERT_TRUE(kept);
  ASSERT_TRUE(roommate::client::use_ways(*p, *kept));
  EXPECT_EQ(p->ways().size(), 2u);
  EXPECT_EQ(p->websocket->server, "vpn.test");
}

TEST(Catalog, LoadsServicesAndRejectsMistakes) {
  auto c = parse_catalog(
      "version = \"1\"\n[[service]]\nid = \"v\"\ndomains = [\"Video.Example\"]\nasn = [64500]\n"
      "ranges_url = \"https://v.example/r\"\nprefixes = [\"203.0.113.0/24\"]\ndefault = false\n",
      "c");
  ASSERT_TRUE(c) << c.error().text();
  ASSERT_EQ(c->services.size(), 1u);
  const auto& s = c->services[0];
  EXPECT_EQ(s.name, "v");
  EXPECT_EQ(s.domains, std::vector<std::string>{"video.example"});
  EXPECT_EQ(s.asns, std::vector<std::uint32_t>{64500});
  EXPECT_FALSE(s.selected);
  EXPECT_EQ(s.prefixes.size(), 1u);
  EXPECT_EQ(parse_catalog("[[service]]\nid = \"v\"\n", "c").error().where, "version");
  EXPECT_EQ(parse_catalog("version = \"1\"\n[[service]]\nid = \"v\"\n[[service]]\nid = \"v\"\n", "c").error().where,
            "service[1].id");
  EXPECT_EQ(parse_catalog("version = \"1\"\n[[service]]\nid = \"v\"\nranges_url = \"http://x\"\n", "c").error().where,
            "service[0].ranges_url");
  EXPECT_EQ(parse_catalog("version = \"1\"\n[[service]]\nid = \"v\"\nprefixes = [\"x\"]\n", "c").error().where,
            "service[0].prefixes");
}

TEST(Users, ParsesAndRejects) {
  const auto u = make_user("alice");
  auto users = parse_users(render_users({u}), "u");
  ASSERT_TRUE(users) << users.error().text();
  ASSERT_EQ(users->size(), 1u);
  EXPECT_EQ((*users)[0].tokens, u.tokens);
  EXPECT_EQ(parse_users(render_users({u, u}), "u").error().where, "user[1].id");
  EXPECT_TRUE(parse_users("", "u") && parse_users("", "u")->empty());
}

TEST(ServerConfig, ClientsAreToldWhatElseIsOffered) {
  auto told = [](const std::string& tunnel, const std::string& mode) {
    const auto c = parse_config(base + tunnel + ws_on + "[routing]\nmode = \"" + mode + "\"\n", "s");
    EXPECT_TRUE(c);
    return offered_ways(*c);
  };
  EXPECT_TRUE(told("", "full").streams);
  EXPECT_TRUE(told("", "full").everything);
  EXPECT_FALSE(told("streams = false\n", "listed").streams);
  EXPECT_FALSE(told("", "listed").everything);
}

TEST(ServerConfig, LinksBreakOnlyWhenTheWayTheyUseChanges) {
  const auto cfg = [](const std::string& text) {
    auto c = parse_config(base + text, "s");
    EXPECT_TRUE(c) << (c ? "" : c.error().text());
    return *c;
  };
  const std::string own = "[websocket]\ncertificate = \"roommate\"\naddress = \"0.0.0.0:8443\"\n";
  EXPECT_FALSE(links_break(cfg(own), cfg(own + "[routing]\nmode = \"full\"\n")));
  EXPECT_FALSE(links_break(cfg(own), cfg(own + "[quic]\nlisten = \"0.0.0.0:8443\"\n")));
  EXPECT_TRUE(links_break(cfg(own), cfg(own + "path = \"/other\"\n")));
  EXPECT_TRUE(links_break(cfg(own), cfg("[websocket]\ncertificate = \"files\"\naddress = \"0.0.0.0:8443\"\n")));
  EXPECT_TRUE(links_break(cfg(own), cfg(reality_on)));
  // Links are for REALITY when it is on: the rest is learned from the server.
  EXPECT_FALSE(links_break(cfg(reality_on + own), cfg(reality_on)));
  EXPECT_TRUE(links_break(cfg(reality_on + own), cfg(own)));
  // Behind a web server without a domain, there were no links that worked.
  EXPECT_FALSE(links_break(cfg(ws_on), cfg(reality_on)));
}
