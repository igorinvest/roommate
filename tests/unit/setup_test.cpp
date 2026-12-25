#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <filesystem>

#include "config.hpp"
#include "fs.hpp"
#include "setup.hpp"
#include "templates.hpp"

using namespace roommated;

namespace {

struct TempDir {
  std::filesystem::path dir = std::filesystem::temp_directory_path() / ("roommate-setup-" + std::to_string(::getpid()));
  TempDir() { std::filesystem::remove_all(dir); }
  ~TempDir() { std::filesystem::remove_all(dir); }
};

std::string text_of(const std::filesystem::path& p) { return roommate::app::read_file(p).value_or("(missing)"); }

// A machine where the ports in `busy` are taken by `owner`, with `sites` on 443. Sites named bad.* do not suit REALITY.
Look machine_with(std::vector<std::uint16_t> busy, std::string owner = "", std::vector<std::string> sites = {}) {
  return {.taken = [busy](std::uint16_t p, bool) { return std::find(busy.begin(), busy.end(), p) != busy.end(); },
          .owner = [owner](std::uint16_t, bool) { return owner; },
          .sites = [sites](const std::string&) { return sites; },
          .check = [](const std::string& name) {
            CoverVerdict v;
            v.reached = true;
            v.warnings = name.starts_with("bad.") ? 1 : 0;
            v.report = v.warnings ? "ok    TLS version 1.3\nWARN  ALPN none\n" : "suitable\n";
            return v;
          }};
}
const Look free_machine = machine_with({});

std::string all(const std::vector<std::string>& lines) {
  std::string out;
  for (const auto& l : lines) {
    out += l + "\n";
  }
  return out;
}

}

TEST(Setup, FreshServerWorksWithoutQuestions) {
  TempDir t;
  const auto file = t.dir / "etc" / "server.toml";
  ASSERT_EQ(setup_command(file, free_machine), 0);
  const auto cfg = load_config(file);
  ASSERT_TRUE(cfg) << cfg.error().text();
  EXPECT_TRUE(cfg->unknown.empty());
  // On by default: WebSocket with Roommate's own certificate, and QUIC, on port 443.
  ASSERT_TRUE(cfg->server.websocket && cfg->server.websocket->tls && cfg->server.quic);
  EXPECT_FALSE(cfg->server.reality);
  EXPECT_EQ(cfg->server.websocket->tls->cert_file, cfg->own_certificate);
  EXPECT_EQ(cfg->server.websocket->listen.str(), "0.0.0.0:443");
  EXPECT_EQ(cfg->server.quic->listen.str(), "0.0.0.0:443");
  EXPECT_EQ(cfg->server.websocket->path.size(), 17u);
  EXPECT_TRUE(cfg->listed());
  EXPECT_EQ(cfg->users, t.dir / "etc" / "users.toml");
  EXPECT_TRUE(load_users(cfg->users) && load_users(cfg->users)->empty());
  const auto catalog = load_catalog(cfg->catalog);
  ASSERT_TRUE(catalog) << catalog.error().text();
  // What the build chose (ROOMMATE_CATALOG), which may be no services at all.
  const auto chosen = parse_catalog(catalog_template, cfg->catalog);
  ASSERT_TRUE(chosen) << chosen.error().text();
  EXPECT_EQ(catalog->services.size(), chosen->services.size());
}

TEST(Setup, SaysWhenNothingGoesThroughTheVpn) {
  TempDir t;
  const auto file = t.dir / "server.toml";
  ASSERT_EQ(setup_command(file, free_machine), 0);
  auto cfg = load_config(file);
  ASSERT_TRUE(cfg) << cfg.error().text();
  const auto catalog = [&](const char* text) {
    ASSERT_TRUE(roommate::app::write_file_like(cfg->catalog, text, 0644));
  };
  catalog("version = \"1\"\n");
  EXPECT_NE(catalog_problem(*cfg).find("nothing goes through the VPN"), std::string::npos);
  catalog("version = \"1\"\n[[service]]\nid = \"a\"\nname = \"A\"\ndomains = [\"a.test\"]\n");
  EXPECT_EQ(catalog_problem(*cfg), "");
  catalog("version = ");
  EXPECT_NE(catalog_problem(*cfg), "");
  cfg->server.routing = roommate::server::RoutingMode::full;
  EXPECT_EQ(catalog_problem(*cfg), "");
}

TEST(Setup, NothingThatIsThereIsChanged) {
  TempDir t;
  const auto file = t.dir / "server.toml";
  ASSERT_EQ(setup_command(file, free_machine), 0);
  const auto config = text_of(file);
  const auto catalog = text_of(t.dir / "catalog.toml");
  ASSERT_TRUE(roommate::app::write_file_like(t.dir / "users.toml", "# mine\n", 0600));
  std::filesystem::remove(t.dir / "catalog.toml");
  ASSERT_EQ(setup_command(file, free_machine), 0);
  EXPECT_EQ(text_of(file), config);
  EXPECT_EQ(text_of(t.dir / "users.toml"), "# mine\n");
  EXPECT_EQ(text_of(t.dir / "catalog.toml"), catalog);
  // A broken configuration is reported, and left as it is.
  ASSERT_TRUE(roommate::app::write_file_like(file, "[reality\n", 0600));
  EXPECT_NE(setup_command(file, free_machine), 0);
  EXPECT_EQ(text_of(file), "[reality\n");
}

TEST(Setup, EveryServerGetsItsOwnKeysAndPath) {
  const auto value = [](const std::string& text, const std::string& key) {
    const auto at = text.find("\n" + key + " = ");
    return text.substr(at, text.find('\n', at + 1) - at);
  };
  const auto a = first_config("/etc/roommate/server.toml", Machine{});
  const auto b = first_config("/etc/roommate/server.toml", Machine{});
  for (const char* key : {"private_key", "short_ids", "path"}) {
    EXPECT_NE(value(a, key), value(b, key)) << key;
    EXPECT_NE(value(a, key), value(server_template, key)) << key;
  }
  // In the usual folder the files are where the defaults say.
  EXPECT_EQ(a.find("[server]"), std::string::npos);
}

TEST(Setup, ClientNetworkAvoidsTheOnesInUse) {
  EXPECT_EQ(free_pool({})->str(), "10.66.0.0/24");
  EXPECT_EQ(free_pool({*roommate::core::Ipv4Prefix::parse("10.66.0.0/16")})->str(), "10.67.0.0/24");
  EXPECT_EQ(free_pool({*roommate::core::Ipv4Prefix::parse("10.0.0.0/8")}), std::nullopt);
  Machine crowded;
  crowded.networks = {*roommate::core::Ipv4Prefix::parse("10.66.0.0/16")};
  EXPECT_NE(first_config("/etc/roommate/server.toml", crowded).find("10.67.0.0/24"),
            std::string::npos);
}

TEST(Setup, OneSuitableWebsiteBecomesTheCover) {
  TempDir t;
  const auto file = t.dir / "server.toml";
  ASSERT_EQ(setup_command(file, machine_with({443}, "nginx", {"www.site.test", "site.test", "_", "*.site.test"})), 0);
  const auto cfg = load_config(file);
  ASSERT_TRUE(cfg) << cfg.error().text();
  ASSERT_TRUE(cfg->server.reality);
  EXPECT_FALSE(cfg->server.websocket || cfg->server.quic);
  EXPECT_EQ(cfg->server.reality->listen.str(), "0.0.0.0:8443");
  EXPECT_EQ(cfg->server.reality->target_host, "127.0.0.1");
  EXPECT_EQ(cfg->server.reality->target_port, 443);
  EXPECT_EQ(cfg->server.reality->server_names, std::vector<std::string>{"site.test"});
  EXPECT_EQ(website(*cfg).kind, SiteKind::own);
  EXPECT_EQ(device_port(*cfg), 8443);
  EXPECT_NE(advice(*cfg).find("port 8443"), std::string::npos);

  const auto m = decide({}, machine_with({443}, "nginx", {"site.test"}));
  const auto r = setup_report(m, {"Video", "Chat"});
  EXPECT_NE(all(r.did).find("Chose port 8443 for devices, because port 443 is used by nginx."), std::string::npos);
  EXPECT_NE(all(r.did).find("your website site.test"), std::string::npos);
  EXPECT_NE(all(r.did).find("Video, Chat"), std::string::npos);
  EXPECT_NE(all(r.advice).find("open TCP port 8443."), std::string::npos);
  EXPECT_NE(all(r.advice).find("Move Roommate to port 443"), std::string::npos);
  EXPECT_NE(all(r.advice).find("can read the name site.test"), std::string::npos);
}

TEST(Setup, WithoutOneSuitableWebsiteItIsWebSocketOnAnotherPort) {
  for (const auto& sites : std::vector<std::vector<std::string>>{{}, {"a.test", "b.test"}, {"bad.test"}}) {
    const auto m = decide({}, machine_with({443, 8443}, "apache2", sites));
    EXPECT_EQ(m.site, "");
    EXPECT_EQ(m.port, 2053);
    const auto cfg = parse_config(first_config("/etc/roommate/server.toml", m), "/etc/roommate/server.toml");
    ASSERT_TRUE(cfg) << cfg.error().text();
    ASSERT_TRUE(cfg->server.websocket && cfg->server.quic);
    EXPECT_FALSE(cfg->server.reality);
    EXPECT_EQ(cfg->server.websocket->listen.str(), "0.0.0.0:2053");
    EXPECT_EQ(cfg->server.quic->listen.str(), "0.0.0.0:2053");
  }
  const auto several = setup_report(decide({}, machine_with({443}, "nginx", {"a.test", "b.test"})), {});
  EXPECT_NE(all(several.did).find("there are several (a.test, b.test)"), std::string::npos);
  const auto unsuited = setup_report(decide({}, machine_with({443}, "nginx", {"bad.test"})), {});
  EXPECT_NE(all(unsuited.did).find("bad.test for REALITY: ALPN none"), std::string::npos);
  // An old site next to the one in use does not count as a second one.
  EXPECT_EQ(decide({}, machine_with({443}, "nginx", {"bad.test", "a.test"})).site, "a.test");
}

TEST(Setup, OwnServiceOnThePortIsNotAnotherProgram) {
  const auto m = decide({}, machine_with({443}, "roommated", {"site.test"}));
  EXPECT_EQ(m.port, 443);
  EXPECT_EQ(m.site, "");
  const auto r = setup_report(decide({}, free_machine), {});
  EXPECT_EQ(all(r.advice).find("Move Roommate"), std::string::npos);
  EXPECT_NE(all(r.advice).find("open TCP port 443 and UDP port 443."), std::string::npos);
}
