#include <gtest/gtest.h>

#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <glaze/glaze.hpp>

#include "commands/catalog_cli.hpp"
#include "commands/config_cli.hpp"
#include "commands/json_out.hpp"
#include "commands/users_cli.hpp"
#include "config/config.hpp"
#include "config/config_text.hpp"
#include "config/edit_lock.hpp"
#include "config/ranges.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "service/control.hpp"

using namespace roommated;

namespace {

struct TempDir {
  std::filesystem::path dir;
  TempDir() {
    static std::atomic<int> n{0};
    dir = std::filesystem::temp_directory_path() /
          ("roommate-admin-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
    std::filesystem::create_directories(dir);
  }
  ~TempDir() { std::filesystem::remove_all(dir); }
};

const std::string reality_server =
    "[tunnel]\npool = \"10.66.0.0/24\"\n"
    "[reality]\nenabled = true\nlisten = \"192.0.2.1:443\"\ntarget = \"a.test:443\"\nserver_names = [\"a.test\"]\n"
    "private_key = \"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\nshort_ids = [\"aa\"]\n";

// Writes server.toml with its users file and catalog in the same folder and no control socket.
std::filesystem::path make_server(const TempDir& t, const std::string& extra = {}) {
  const auto file = t.dir / "server.toml";
  const std::string text =
      reality_server + "[server]\nusers = \"" + (t.dir / "users.toml").string() + "\"\ncontrol = \"\"\n" + extra;
  EXPECT_TRUE(roommate::app::write_file_like(file, text, 0600));
  return file;
}

struct Run {
  int code = 0;
  std::string out;
};

template <typename Command>
Run run(Command command, const std::filesystem::path& config, std::vector<std::string> args) {
  std::vector<char*> argv;
  for (auto& a : args) {
    argv.push_back(a.data());
  }
  testing::internal::CaptureStdout();
  const int code = command(config, static_cast<int>(argv.size()), argv.data());
  return {code, testing::internal::GetCapturedStdout()};
}

}

// What a program reading the output gets: one object per line, for these tests read back with
// the fields they look at. Glaze reads only types with linkage, so not in an unnamed namespace.
namespace admin_json_read {

struct ErrorBody {
  std::string key;
  std::string message;
};
struct ErrorOnly {
  ErrorBody error;
};
struct UserBody {
  std::string name;
  bool enabled = false;
};
struct Listed {
  std::vector<UserBody> users;
};
struct Key {
  std::string key;
  std::string kind;
};
struct Keys {
  std::vector<Key> keys;
};

}

namespace {

// config_command with a website that suits REALITY, so the tests use no network.
int settings_command(const std::filesystem::path& config, int argc, char** argv) {
  return config_command(config, argc, argv, [](const std::string&, std::uint16_t, const std::string&) {
    CoverVerdict v;
    v.reached = true;
    v.profile.version = 0x0304;
    v.profile.verified = true;
    return v;
  });
}

}

namespace {

using namespace admin_json_read;

constexpr glz::opts lenient{.error_on_unknown_keys = false};

template <typename T>
T parse(const std::string& line) {
  T v{};
  const auto ec = glz::read<lenient>(v, line);
  EXPECT_FALSE(ec) << line;
  EXPECT_FALSE(line.empty());
  EXPECT_EQ(line.back(), '\n');
  EXPECT_EQ(line.find('\n'), line.size() - 1) << "one line";
  return v;
}

}

TEST(AdminJson, PausedUserIsListedAsPaused) {
  TempDir t;
  const auto cfg = make_server(t);
  ASSERT_EQ(run(users_command, cfg, {"add", "ivan", "--json"}).code, 0);
  ASSERT_EQ(run(users_command, cfg, {"add", "olga", "--json"}).code, 0);
  ASSERT_EQ(run(users_command, cfg, {"disable", "ivan", "--json"}).code, 0);
  const auto l = parse<Listed>(run(users_command, cfg, {"list", "--json"}).out);
  ASSERT_EQ(l.users.size(), 2u);
  EXPECT_EQ(l.users[0].name, "ivan");
  EXPECT_FALSE(l.users[0].enabled);
  EXPECT_TRUE(l.users[1].enabled);
}

TEST(AdminJson, UserErrorsAreObjectsWithTheUsualExitCode) {
  TempDir t;
  const auto cfg = make_server(t);
  ASSERT_EQ(run(users_command, cfg, {"add", "ivan", "--json"}).code, 0);

  auto r = run(users_command, cfg, {"add", "ivan", "--json"});
  EXPECT_EQ(r.code, 2);
  EXPECT_EQ(parse<ErrorOnly>(r.out).error.message, "user ivan already exists");

  r = run(users_command, cfg, {"remove", "nobody", "--json"});
  EXPECT_EQ(r.code, 2);
  EXPECT_EQ(parse<ErrorOnly>(r.out).error.message, "no user nobody");

  r = run(users_command, cfg, {"add", "bad name", "--json"});
  EXPECT_EQ(r.code, 1);
  EXPECT_NE(parse<ErrorOnly>(r.out).error.message.find("NAME"), std::string::npos);

  r = run(users_command, cfg, {"add", "w", "--via", "ws", "--json"});
  EXPECT_EQ(r.code, 1);
  EXPECT_NE(parse<ErrorOnly>(r.out).error.message.find("WebSocket"), std::string::npos);
}

TEST(AdminJson, ConfigValuesKeepTheirType) {
  TempDir t;
  const auto cfg = make_server(t, "[log]\nstats_interval_s = 60\n");

  auto r = run(settings_command, cfg, {"get", "tunnel.pool", "--json"});
  EXPECT_EQ(r.out, "{\"key\":\"tunnel.pool\",\"set\":true,\"value\":\"10.66.0.0/24\",\"default\":\"\"}\n");
  r = run(settings_command, cfg, {"get", "log.stats_interval_s", "--json"});
  EXPECT_NE(r.out.find("\"value\":60,"), std::string::npos) << r.out;
  r = run(settings_command, cfg, {"get", "tunnel.dns", "--json"});
  EXPECT_NE(r.out.find("\"set\":false"), std::string::npos) << r.out;
  EXPECT_EQ(r.out.find("\"value\""), std::string::npos) << r.out;

  r = run(settings_command, cfg, {"set", "tunnel.dns", "1.1.1.1, 9.9.9.9", "--json"});
  EXPECT_EQ(r.code, 0);
  EXPECT_EQ(r.out,
            "{\"key\":\"tunnel.dns\",\"set\":true,\"value\":[\"1.1.1.1\",\"9.9.9.9\"],\"default\":\"\","
            "\"restart\":true}\n");
  r = run(settings_command, cfg, {"get", "reality.enabled", "--json"});
  EXPECT_NE(r.out.find("\"value\":true"), std::string::npos) << r.out;
}

TEST(AdminJson, ProfileSettingsSayWhoNeedsANewLink) {
  TempDir t;
  const auto cfg = make_server(t);
  ASSERT_EQ(run(users_command, cfg, {"add", "ivan", "--json"}).code, 0);
  ASSERT_EQ(run(users_command, cfg, {"add", "olga", "--json"}).code, 0);
  ASSERT_EQ(run(users_command, cfg, {"disable", "olga", "--json"}).code, 0);

  auto r = run(settings_command, cfg, {"set", "reality.server_names", "www.other.test", "--json"});
  EXPECT_EQ(r.code, 0);
  EXPECT_NE(r.out.find("\"new_links\":true,\"users\":[\"ivan\"]"), std::string::npos) << r.out;

  r = run(settings_command, cfg, {"set", "reality.server_names", "www.other.test", "--json"});
  EXPECT_EQ(r.out.find("new_links"), std::string::npos) << r.out;

  r = run(settings_command, cfg, {"set", "tunnel.mtu", "1400", "--json"});
  EXPECT_EQ(r.out.find("new_links"), std::string::npos) << r.out;
}

TEST(AdminJson, ConfigErrorsNameTheSetting) {
  TempDir t;
  const auto cfg = make_server(t);
  const auto before = roommate::app::read_file(cfg);

  auto r = run(settings_command, cfg, {"set", "tunnel.mtu", "100", "--json"});
  EXPECT_EQ(r.code, 2);
  auto e = parse<ErrorOnly>(r.out).error;
  EXPECT_EQ(e.key, "tunnel.mtu");
  EXPECT_FALSE(e.message.empty());

  r = run(settings_command, cfg, {"set", "tunnel.mtu", "abc", "--json"});
  EXPECT_EQ(r.code, 1);
  EXPECT_EQ(parse<ErrorOnly>(r.out).error.key, "tunnel.mtu");

  r = run(settings_command, cfg, {"get", "tunnel.nope", "--json"});
  EXPECT_EQ(r.code, 1);
  EXPECT_EQ(parse<ErrorOnly>(r.out).error.key, "tunnel.nope");

  r = run(settings_command, cfg, {"unset", "tunnel.pool", "--json"});
  EXPECT_EQ(r.code, 2);
  EXPECT_EQ(parse<ErrorOnly>(r.out).error.key, "tunnel.pool");
  EXPECT_EQ(roommate::app::read_file(cfg), before);
}

TEST(AdminJson, SeveralSettingsAreSavedTogetherOrNotAtAll) {
  TempDir t;
  const auto cfg = make_server(t);
  const auto before = roommate::app::read_file(cfg);
  // Each alone would be refused: a server needs a way in, and two cannot share a port.
  auto r = run(settings_command, cfg, {"set", "reality.enabled", "false", "--json"});
  EXPECT_EQ(r.code, 2) << r.out;
  r = run(settings_command, cfg, {"set", "tunnel.mtu", "1400", "tunnel.pool", "nope", "--json"});
  EXPECT_EQ(parse<ErrorOnly>(r.out).error.key, "tunnel.pool");
  EXPECT_EQ(run(settings_command, cfg, {"set", "tunnel.mtu", "1400", "tunnel.pool"}).code, 1);
  EXPECT_EQ(roommate::app::read_file(cfg), before);
  r = run(settings_command, cfg,
          {"set", "reality.enabled", "false", "websocket.enabled", "true", "websocket.certificate", "roommate",
           "quic.enabled", "false", "--json"});
  EXPECT_EQ(r.code, 0) << r.out;
  const auto now = roommated::load_config(cfg);
  ASSERT_TRUE(now);
  EXPECT_FALSE(now->server.reality);
  EXPECT_TRUE(now->server.websocket->tls);
}

TEST(AdminJson, RealityTakesOnlyAWebsiteThatFits) {
  TempDir t;
  const auto cfg = make_server(t);
  const auto before = roommate::app::read_file(cfg);
  const auto set = [&](CoverVerdict v) {
    std::vector<std::string> args{"set", "reality.target", "www.new.test:443", "--json"};
    std::vector<char*> argv;
    for (auto& a : args) {
      argv.push_back(a.data());
    }
    testing::internal::CaptureStdout();
    (void)config_command(cfg, static_cast<int>(argv.size()), argv.data(),
                         [v](const std::string&, std::uint16_t, const std::string&) { return v; });
    return testing::internal::GetCapturedStdout();
  };
  CoverVerdict v;
  EXPECT_NE(set(v).find("no HTTPS website answers at www.new.test:443"), std::string::npos);
  v.reached = true;
  v.profile.version = 0x0303;
  EXPECT_NE(set(v).find("does not use TLS 1.3"), std::string::npos);
  v.profile.version = 0x0304;
  EXPECT_NE(set(v).find("no valid certificate"), std::string::npos);
  EXPECT_EQ(roommate::app::read_file(cfg), before);
  v.profile.verified = true;
  EXPECT_NE(set(v).find("\"set\":true"), std::string::npos);
}

TEST(AdminJson, ConfigKeysListEverySetting) {
  TempDir t;
  const auto cfg = make_server(t);
  const auto r = run(settings_command, cfg, {"keys", "--json"});
  const auto k = parse<Keys>(r.out);
  EXPECT_EQ(k.keys.size(), config_keys().size());
  bool pool = false;
  for (const auto& key : k.keys) {
    EXPECT_TRUE(key.kind == "text" || key.kind == "integer" || key.kind == "boolean" || key.kind == "texts" ||
                key.kind == "integers")
        << key.key;
    pool = pool || (key.key == "tunnel.pool" && key.kind == "text");
  }
  EXPECT_TRUE(pool);
}

TEST(AdminJson, ConfigListGivesEverySettingWithItsValue) {
  TempDir t;
  const auto cfg = make_server(t, "[log]\nstats_interval_s = 60\n");
  const auto r = run(settings_command, cfg, {"list", "--json"});
  EXPECT_EQ(r.code, 0);
  roommate::admin::SettingListDoc list;
  ASSERT_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(list, r.out)) << r.out;
  ASSERT_EQ(list.settings.size(), config_keys().size());
  for (const auto& s : list.settings) {
    const auto one = run(settings_command, cfg, {"get", s.key, "--json"});
    roommate::admin::SettingDoc d;
    ASSERT_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(d, one.out)) << one.out;
    EXPECT_EQ(s.set, d.set) << s.key;
    EXPECT_EQ(s.value.has_value(), d.value.has_value()) << s.key;
    EXPECT_EQ(s.fallback, d.fallback) << s.key;
    EXPECT_FALSE(s.help.empty()) << s.key;
  }
  EXPECT_NE(r.out.find("\"key\":\"log.stats_interval_s\",\"kind\":\"integer\""), std::string::npos);
  EXPECT_NE(r.out.find("\"set\":true,\"value\":60,\"label\":\"Counters every\""), std::string::npos) << r.out;
}

TEST(AdminJson, CatalogListShowsServicesWithTheirRanges) {
  TempDir t;
  const auto catalog = t.dir / "catalog.toml";
  const auto ranges = t.dir / "ranges.toml";
  ASSERT_TRUE(roommate::app::write_file_like(catalog,
                                             "version = \"7\"\n"
                                             "[[service]]\nid = \"one\"\nname = \"One\"\ndomains = [\"one.test\"]\n"
                                             "prefixes = [\"192.0.2.0/24\"]\nreviewed = true\n"
                                             "[[service]]\nid = \"two\"\nname = \"Two\"\ndomains = [\"two.test\"]\n"
                                             "asn = [64500]\nreviewed = true\ndefault = false\n",
                                             0600));
  ASSERT_TRUE(save_ranges(ranges, {{"two",
                                    {1700000000,
                                     {*roommate::core::Ipv4Prefix::parse("198.51.100.0/24"),
                                      *roommate::core::Ipv4Prefix::parse("203.0.113.0/24")}}}}));
  const auto cfg =
      make_server(t, "[routing]\ncatalog = \"" + catalog.string() + "\"\nranges = \"" + ranges.string() + "\"\n");
  const auto r = run(catalog_command, cfg, {"list", "--json"});
  ASSERT_EQ(r.code, 0) << r.out;
  EXPECT_EQ(r.out,
            "{\"version\":\"7\",\"services\":["
            "{\"id\":\"one\",\"name\":\"One\",\"default\":true,\"domains\":[\"one.test\"],\"prefixes\":1,"
            "\"downloads\":false,\"ranges\":0,\"updated\":0,\"addresses\":[\"192.0.2.0/24\"],\"list\":\"\"},"
            "{\"id\":\"two\",\"name\":\"Two\",\"default\":false,\"domains\":[\"two.test\"],\"prefixes\":0,"
            "\"downloads\":true,\"ranges\":2,\"updated\":1700000000,\"addresses\":[\"AS64500\"],\"list\":\"\"}]}\n");
}

TEST(AdminJson, RefusedServiceLeavesTheCatalogAsItWas) {
  TempDir t;
  const auto catalog = t.dir / "catalog.toml";
  const auto cfg = make_server(t, "[routing]\ncatalog = \"" + catalog.string() + "\"\n");
  // The first one makes the file.
  auto r = run(catalog_command, cfg, {"add", "One", "one.test", "AS64500", "--json"});
  EXPECT_NE(r.out.find("{\"service\":{\"id\":\"one\",\"name\":\"One\",\"default\":true,\"domains\":[\"one.test\"],"
                       "\"prefixes\":0,\"downloads\":true,\"ranges\":0,\"updated\":0,\"addresses\":[\"AS64500\"],"
                       "\"list\":\"\"},\"applied\":{"),
            std::string::npos)
      << r.out;
  const auto before = roommate::app::read_file(catalog);
  ASSERT_TRUE(before);
  r = run(catalog_command, cfg, {"add", "Two", "two.test", "nonsense", "--json"});
  EXPECT_EQ(r.code, roommate::app::exit_config);
  EXPECT_TRUE(r.out.starts_with("{\"error\":")) << r.out;
  EXPECT_EQ(roommate::app::read_file(catalog), before);
}

TEST(AdminJson, RemovedServiceTakesItsDownloadsWithIt) {
  TempDir t;
  const auto catalog = t.dir / "catalog.toml";
  const auto ranges = t.dir / "ranges.toml";
  const auto cfg =
      make_server(t, "[routing]\ncatalog = \"" + catalog.string() + "\"\nranges = \"" + ranges.string() + "\"\n");
  run(catalog_command, cfg, {"add", "One", "one.test", "--list", "one", "--json"});
  run(catalog_command, cfg, {"add", "Two", "two.test", "--json"});
  ASSERT_TRUE(save_ranges(ranges, {{"one", {1, {}, "one", {"new.test"}}}, {"two", {1, {}}}}));
  auto r = run(catalog_command, cfg, {"list", "--json"});
  EXPECT_NE(r.out.find("\"domains\":[\"new.test\"]"), std::string::npos) << r.out;
  const auto before = roommate::app::read_file(catalog);
  r = run(catalog_command, cfg, {"remove", "none", "--json"});
  EXPECT_EQ(r.code, roommate::app::exit_config);
  EXPECT_TRUE(r.out.starts_with("{\"error\":")) << r.out;
  EXPECT_EQ(roommate::app::read_file(catalog), before);
  r = run(catalog_command, cfg, {"remove", "one", "--json"});
  EXPECT_TRUE(r.out.starts_with("{\"id\":\"one\",\"applied\":{")) << r.out;
  const auto left = load_ranges(ranges);
  ASSERT_TRUE(left);
  EXPECT_FALSE(left->contains("one")) << "a new service with this id would start with old sites";
  EXPECT_TRUE(left->contains("two"));
}

TEST(AdminJson, CatalogTooLongForQuicIsRefused) {
  std::string sites;
  for (int i = 0; i < 4000; ++i) {
    sites += "site-number-" + std::to_string(i) + ".test ";
  }
  for (const bool quic : {true, false}) {
    TempDir t;
    const auto catalog = t.dir / "catalog.toml";
    const auto cfg = make_server(t, "[routing]\ncatalog = \"" + catalog.string() + "\"\n" +
                                        (quic ? "[websocket]\nenabled = true\ncertificate = \"roommate\"\n"
                                                "address = \"192.0.2.1:8443\"\npath = \"/tunnel\"\n"
                                                "[quic]\nenabled = true\nlisten = \"192.0.2.1:8443\"\n"
                                              : ""));
    ASSERT_TRUE(load_config(cfg)) << load_config(cfg).error().text();
    const auto r = run(catalog_command, cfg, {"add", "Big", sites, "--json"});
    EXPECT_EQ(r.out.find("too long for clients") != std::string::npos, quic) << r.out.substr(0, 300);
    EXPECT_EQ(std::filesystem::exists(catalog), !quic);
  }
}

TEST(AdminJson, AppliedSaysWhatHappened) {
  TempDir t;
  EXPECT_EQ(json::applied_doc(apply_change({}, "users")).state, roommate::admin::ApplyState::by_hand);
  EXPECT_EQ(json::applied_doc(apply_change(t.dir / "control.sock", "users")).state,
            roommate::admin::ApplyState::not_running);
  std::string reply = "ok closed=2";
  auto server = ControlServer::start(t.dir / "control.sock", [&](std::string_view) { return reply; });
  ASSERT_TRUE(server) << server.error();
  auto d = json::applied_doc(apply_change(t.dir / "control.sock", "users"));
  EXPECT_EQ(d.state, roommate::admin::ApplyState::applied);
  EXPECT_EQ(d.closed, 2);
  reply = "error bad";
  EXPECT_EQ(json::applied_doc(apply_change(t.dir / "control.sock", "users")).state,
            roommate::admin::ApplyState::refused);
}

TEST(EditLockTest, SecondHolderWaitsThenGetsBusy) {
  TempDir t;
  const auto file = t.dir / "server.toml";
  auto first = lock_edits(file, std::chrono::milliseconds(0));
  ASSERT_TRUE(first) << first.error();
  EXPECT_TRUE(std::filesystem::exists(lock_path(file)));
  const auto start = std::chrono::steady_clock::now();
  auto second = lock_edits(file, std::chrono::milliseconds(200));
  ASSERT_FALSE(second);
  EXPECT_TRUE(second.error().starts_with("busy")) << second.error();
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(200));
  {
    auto released = std::move(*first);
  }
  EXPECT_TRUE(lock_edits(file, std::chrono::milliseconds(0)));
}

TEST(EditLockTest, UserCommandWaitsForTheLock) {
  TempDir t;
  const auto cfg = make_server(t);
  auto held = lock_edits(cfg, std::chrono::milliseconds(0));
  ASSERT_TRUE(held);
  std::thread release([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto gone = std::move(*held);
  });
  const auto start = std::chrono::steady_clock::now();
  const auto r = run(users_command, cfg, {"add", "ivan", "--json"});
  release.join();
  EXPECT_EQ(r.code, 0) << r.out;
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(250));
}

TEST(AdminJson, EverySettingHasWordsForPeople) {
  const std::set<std::string_view> panes{"website", "traffic", "advanced", ""};
  std::set<std::string_view> seen;
  for (const auto& k : config_keys()) {
    const std::string key = std::string(k.section) + "." + std::string(k.name);
    const auto* t = roommated::find_text(key);
    ASSERT_NE(t, nullptr) << key << " has no entry in config_text.cpp";
    EXPECT_FALSE(t->label.empty()) << key;
    EXPECT_FALSE(t->explain.empty()) << key;
    EXPECT_TRUE(panes.contains(t->pane)) << key << ": " << t->pane;
    seen.insert(t->key);
  }
  EXPECT_EQ(seen.size(), roommated::setting_texts().size()) << "an entry in config_text.cpp names no setting";
}

TEST(AdminJson, ConfigListChoicesAreAccepted) {
  TempDir t;
  const auto cfg = make_server(t);
  const auto r = run(settings_command, cfg, {"list", "--json"});
  roommate::admin::SettingListDoc list;
  ASSERT_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(list, r.out)) << r.out;
  // REALITY has port 443 here, so the custom certificate needs another one first.
  EXPECT_NE(
      run(settings_command, cfg, {"set", "websocket.certificate", "roommate", "--json"}).out.find("websocket.address"),
      std::string::npos);
  EXPECT_EQ(run(settings_command, cfg, {"set", "websocket.address", "0.0.0.0:8443", "--json"}).code, 0);
  int with_choices = 0;
  // "files" needs a certificate that was sent before.
  EXPECT_NE(run(settings_command, cfg, {"set", "websocket.certificate", "files", "--json"})
                .out.find("no certificate was sent yet"),
            std::string::npos);
  for (const auto& s : list.settings) {
    EXPECT_FALSE(s.label.empty()) << s.key;
    for (const auto& c : s.choices) {
      ++with_choices;
      if (c == "files") {
        continue;
      }
      const auto set = run(settings_command, cfg, {"set", s.key, c, "--json"});
      EXPECT_EQ(set.code, 0) << s.key << " = " << c << ": " << set.out;
    }
  }
  EXPECT_GE(with_choices, 10);
  EXPECT_NE(r.out.find("\"key\":\"reality.server_names\""), std::string::npos);
  EXPECT_NE(r.out.find("\"links\":true"), std::string::npos);
}
