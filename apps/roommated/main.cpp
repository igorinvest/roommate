#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <expected>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <pthread.h>
#include <unistd.h>

#include "commands/catalog_cli.hpp"
#include "commands/config_cli.hpp"
#include "commands/json_out.hpp"
#include "commands/remote.hpp"
#include "commands/selftest.hpp"
#include "commands/setup.hpp"
#include "commands/status.hpp"
#include "commands/users_cli.hpp"
#include "config/config.hpp"
#include "config/ranges.hpp"
#include "core/base/base64.hpp"
#include "core/base/text.hpp"
#include "core/reality/reality.hpp"
#include "exit_codes.hpp"
#include "machine/certificate.hpp"
#include "machine/cover_check.hpp"
#include "machine/ports.hpp"
#include "machine/relay.hpp"
#include "machine/site_finder.hpp"
#include "messages.hpp"
#include "platform/linux/server_net.hpp"
#include "proc.hpp"
#include "server/server.hpp"
#include "service/control.hpp"
#include "service/file_policy.hpp"
#include "service/log.hpp"
#include "service/usage.hpp"
#include "service/users_auth.hpp"

namespace {

using roommate::app::exit_config;
using roommate::app::exit_ok;
using roommate::app::exit_runtime;
using roommate::app::exit_usage;
using roommate::app::report;

roommate::log::Level parse_level(const std::string& s) {
  if (s == "debug") {
    return roommate::log::Level::debug;
  }
  if (s == "warn") {
    return roommate::log::Level::warn;
  }
  if (s == "error") {
    return roommate::log::Level::error;
  }
  return roommate::log::Level::info;
}

int reality_check(const std::string& arg, const std::string& sni_arg) {
  std::string host = arg;
  std::uint16_t port = 443;
  if (auto colon = host.rfind(':'); colon != std::string::npos && host.find(':') == colon) {
    auto p = roommate::core::parse_port(std::string_view(host).substr(colon + 1));
    if (!p) {
      std::fprintf(stderr, "error: expected HOST or HOST:PORT with a port from 1 to 65535\n");
      return exit_usage;
    }
    port = *p;
    host.resize(colon);
  }
  const auto v = roommated::check_cover(host, port, sni_arg.empty() ? host : sni_arg);
  std::fputs(v.report.c_str(), stdout);
  return v.reached && v.warnings == 0 ? 0 : 1;
}

// Prints the websites found, one on each line.
int reality_find(const std::string& arg) {
  auto area = roommate::core::Ipv4Prefix::parse(arg.find('/') == std::string::npos ? arg + "/24" : arg);
  const auto self = roommate::core::Ipv4::parse(arg.substr(0, arg.find('/')));
  if (!area || !self || area->len < roommated::widest_search) {
    std::fprintf(stderr, "error: expected this server's IPv4 address, or ADDRESS/LENGTH with a length from 24 to 32\n");
    return exit_usage;
  }
  const auto found = roommated::find_sites(*area, *self, roommated::real_neighbourhood());
  for (const auto& site : found) {
    std::printf("%s\n", site.c_str());
  }
  return found.empty() ? 1 : exit_ok;
}

std::int64_t rss_kb() {
  std::FILE* f = std::fopen("/proc/self/status", "r");
  if (f == nullptr) {
    return 0;
  }
  char buf[256];
  long kb = 0;
  while (std::fgets(buf, sizeof(buf), f) != nullptr) {
    if (std::sscanf(buf, "VmRSS: %ld kB", &kb) == 1) {
      break;
    }
  }
  std::fclose(f);
  return kb;
}

int usage() {
  std::fprintf(
      stderr,
      "usage: roommated [-c CONFIG] [--check] [--net-params] [--reality-keygen] [--reality-check HOST[:PORT] [SNI]]\n"
      "       roommated --reality-find ADDRESS[/LENGTH]\n"
      "       roommated [-c CONFIG] user list|add|config|link|relay|remove|enable|disable ... [--json]\n"
      "       roommated [-c CONFIG] config keys|get|set|unset|import-certificate ... [--json]\n"
      "       roommated [-c CONFIG] certificate\n"
      "       roommated [-c CONFIG] catalog list|add|remove|refresh ... [--json]\n"
      "       roommated [-c CONFIG] status [--json]\n"
      "       roommated [-c CONFIG] reload\n"
      "       roommated [-c CONFIG] restart\n"
      "       roommated [-c CONFIG] setup\n"
      "       roommated [-c CONFIG] selftest [--domain NAME] [--json]\n");
  return exit_usage;
}

// Tells the running server to re-read users, catalog and certificates, after editing them by hand.
int reload_command(const std::filesystem::path& config_path) {
  auto loaded = roommated::load_sources_config(config_path);
  if (!loaded) {
    report(loaded.error());
    return exit_config;
  }
  if (loaded->control.empty()) {
    std::fprintf(stderr, "error: %s: server.control is empty; use 'systemctl reload roommated'\n", config_path.c_str());
    return exit_config;
  }
  const auto applied = roommated::apply_change(loaded->control, "all");
  std::fprintf(stderr, "%s\n", applied.text.c_str());
  return applied.ok ? exit_ok : exit_runtime;
}

// Restarts the roommated service, after checking the configuration: applies settings that need a
// restart, and starts the service if it is stopped. Programs that manage the server over SSH use it,
// since their key may run only roommated.
int restart_command(const std::filesystem::path& config_path) {
  if (::geteuid() != 0) {
    std::fprintf(stderr, "error: restarting the service needs root: sudo roommated restart\n");
    return exit_usage;
  }
  auto loaded = roommated::load_config(config_path);
  if (!loaded) {
    report(loaded.error());
    std::fprintf(stderr, "not restarted: fix the configuration first\n");
    return exit_config;
  }
  // Refused while the running server still works: with a port taken, the new one would not start.
  if (const auto taken = roommated::taken_ports(*loaded); !taken.empty()) {
    for (const auto& t : taken) {
      std::fprintf(stderr, "error: %s\n", t.c_str());
    }
    std::fprintf(stderr, "not restarted\n");
    return exit_config;
  }
  if (roommate::app::run({"systemctl", "restart", "roommated.service"}) != 0) {
    std::fprintf(stderr, "error: systemctl restart roommated failed; see: journalctl -u roommated\n");
    return exit_runtime;
  }
  std::fprintf(stderr, "roommated restarted\n");
  return exit_ok;
}

void warn_unknown(const std::filesystem::path& path, const roommated::DaemonConfig& cfg) {
  for (const auto& k : cfg.unknown) {
    std::fprintf(stderr, "warning: %s: %s: unknown setting, ignored (see: roommated config keys)\n", path.c_str(),
                 k.c_str());
  }
}

}

static int run_main(int argc, char** argv) {
  std::filesystem::path config_path = "/etc/roommate/server.toml";
  bool check_only = false;
  bool net_params = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if ((a == "-c" || a == "--config") && i + 1 < argc) {
      config_path = argv[++i];
    } else if (a == "user") {
      return roommated::users_command(config_path, argc - i - 1, argv + i + 1);
    } else if (a == "setup" && i + 1 == argc) {
      return roommated::setup_command(config_path);
    } else if (a == "status") {
      return roommated::status_command(config_path, argc - i - 1, argv + i + 1);
    } else if (a == "selftest") {
      return roommated::selftest_command(config_path, argc - i - 1, argv + i + 1);
    } else if (a == "config") {
      return roommated::config_command(config_path, argc - i - 1, argv + i + 1);
    } else if (a == "certificate" && i + 1 == argc) {
      return roommated::certificate_command(config_path);
    } else if (a == "catalog") {
      return roommated::catalog_command(config_path, argc - i - 1, argv + i + 1);
    } else if (a == "reload" && i + 1 == argc) {
      return reload_command(config_path);
    } else if (a == "restart" && i + 1 == argc) {
      return restart_command(config_path);
    } else if (a == "--check") {
      check_only = true;
    } else if (a == "--net-params") {
      net_params = true;
    } else if (a == "--reality-keygen") {
      const auto k = roommate::core::reality::generate_key();
      std::printf("private_key = \"%s\"\npublic_key = \"%s\"\n", roommate::core::base64::encode(k.priv, true).c_str(),
                  roommate::core::base64::encode(k.pub, true).c_str());
      return exit_ok;
    } else if (a == "--reality-find" && i + 2 == argc) {
      return reality_find(argv[i + 1]);
    } else if (a == "--reality-check" && i + 1 < argc) {
      const std::string target = argv[++i];
      const std::string sni = i + 1 < argc && argv[i + 1][0] != '-' ? argv[++i] : "";
      return reality_check(target, sni);
    } else {
      return usage();
    }
  }

  auto loaded = roommated::load_config(config_path);
  if (!loaded) {
    report(loaded.error());
    return exit_config;
  }
  roommated::DaemonConfig& cfg = *loaded;
  warn_unknown(config_path, cfg);
  if (net_params) {
    // The IPv6 range is there only when clients may have IPv6.
    std::printf("%s %s%s\n", cfg.server.tun_name.c_str(), cfg.server.pool.str().c_str(),
                cfg.server.ipv6 ? (" " + roommate::server::pool6.str()).c_str() : "");
    return exit_ok;
  }
  auto loaded_users = roommated::load_users(cfg.users);
  if (!loaded_users) {
    report(loaded_users.error());
    return exit_config;
  }
  std::vector<roommated::User> users = std::move(*loaded_users);
  if (check_only && cfg.listed()) {
    if (auto catalog = roommated::load_catalog(cfg.catalog); !catalog) {
      report(catalog.error());
      return exit_config;
    }
  }
  if (check_only) {
    return exit_ok;
  }

  if (auto problem = roommated::prepare_certificates(cfg)) {
    report(*problem);
    return exit_config;
  }

  if (cfg.server.relay) {
    if (auto problem = roommated::prepare_relay(cfg)) {
      report(*problem);
      std::fprintf(stderr, "error: the relay is off until this is fixed; the rest of the server works\n");
      cfg.server.relay.reset();
    }
  }

  sigset_t sigs;
  sigemptyset(&sigs);
  sigaddset(&sigs, SIGINT);
  sigaddset(&sigs, SIGTERM);
  sigaddset(&sigs, SIGHUP);
  pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  const auto level = parse_level(cfg.log_level);
  const auto format = cfg.log_format == "kv" ? roommated::LogFormat::kv : roommated::LogFormat::text;
  roommate::server::ServerSettings settings = cfg.server;
  settings.ways = roommated::offered_ways(cfg);
  auto policy = std::make_shared<roommated::FilePolicy>();
  // Loads the catalog and its downloaded ranges into the policy. A missing or broken ranges file only
  // loses the downloaded ranges, with a warning.
  auto load_policy = [&]() -> std::optional<roommate::app::AppError> {
    if (!cfg.listed()) {
      return std::nullopt;
    }
    auto catalog = roommated::load_catalog(cfg.catalog);
    if (!catalog) {
      return catalog.error();
    }
    auto ranges = roommated::load_ranges(cfg.ranges);
    if (!ranges) {
      report(ranges.error());
    }
    roommated::merge_ranges(*catalog, ranges.value_or(roommated::RangesFile{}));
    policy->replace(*catalog);
    return std::nullopt;
  };
  if (auto problem = load_policy()) {
    report(*problem);
    return exit_config;
  }
  auto auth = std::make_shared<roommated::UsersAuth>();
  auth->replace(users);
  roommate::server::ServerHooks hooks;
  hooks.net = std::make_shared<roommate::platform::lnx::ServerNetSetup>();
  hooks.auth = auth;
  hooks.log = roommated::make_log_sink(level, format);
  hooks.policy = policy;
  if (settings.reality && cfg.reality_shaping) {
    const auto pub = roommate::core::reality::public_key(settings.reality->private_key);
    const auto params = roommate::core::shaping_params(pub);
    hooks.shaping = [params] { return roommate::core::make_shaping_reality(params); };
  }

  auto server = roommate::server::Server::create(settings, hooks);
  if (!server) {
    std::fprintf(stderr, "error: %s\n", roommate::app::errc_text(server.error()));
    return exit_config;
  }

  // Re-reads files the server can take while it runs. SIGHUP and `reload all` take all of them;
  // the user and catalog commands only theirs. Returns the number of sessions closed because
  // their user is gone or disabled, or what went wrong.
  std::mutex reload_mutex;
  auto reload = [&](bool users_file, bool catalog_files, bool certificates) -> std::expected<std::size_t, std::string> {
    std::lock_guard lock(reload_mutex);
    std::string problems;
    std::size_t closed = 0;
    if (users_file) {
      if (auto fresh = roommated::load_users(cfg.users); !fresh) {
        report(fresh.error());
        problems = fresh.error().text();
      } else {
        auth->replace(*fresh);
        roommated::log_line(roommate::log::Level::info, "users reloaded");
        auto done = std::make_shared<std::promise<std::size_t>>();
        auto result = done->get_future();
        (*server)->users_changed([done](std::size_t n) { done->set_value(n); });
        if (result.wait_for(std::chrono::seconds(5)) == std::future_status::ready) {
          closed = result.get();
        } else {
          problems = "the server did not close the sessions of removed users in time";
        }
      }
    }
    if (certificates && ((settings.websocket && settings.websocket->tls) || settings.quic || settings.relay)) {
      (*server)->reload_certificates();
    }
    if (catalog_files && cfg.listed()) {
      if (auto problem = load_policy()) {
        report(*problem);
        problems += (problems.empty() ? "" : "; ") + problem->text();
      } else {
        (*server)->policy_changed();
        roommated::log_line(roommate::log::Level::info, "catalog reloaded");
      }
    }
    if (!problems.empty()) {
      return std::unexpected(problems);
    }
    return closed;
  };

  // Each user's traffic: the server counts from its start, the book adds it up per month and keeps
  // it in server.usage across restarts.
  const auto started_at = std::time(nullptr);
  std::mutex usage_mutex;
  roommated::UsageBook usage([&] {
    if (cfg.usage.empty()) {
      return roommated::UsageFile{};
    }
    auto file = roommated::load_usage(cfg.usage);
    if (!file) {
      report(file.error());
      std::fprintf(stderr, "warning: %s: starting the traffic counts over\n", cfg.usage.c_str());
    }
    return file.value_or(roommated::UsageFile{});
  }());
  bool usage_save_failed = false;
  auto traffic_now = [&]() -> std::optional<std::vector<roommate::server::UserTraffic>> {
    auto done = std::make_shared<std::promise<std::vector<roommate::server::UserTraffic>>>();
    auto result = done->get_future();
    (*server)->traffic([done](std::vector<roommate::server::UserTraffic> t) { done->set_value(std::move(t)); });
    if (result.wait_for(std::chrono::seconds(3)) != std::future_status::ready) {
      return std::nullopt;
    }
    return result.get();
  };
  // Takes the server's counts into the book; with `save`, also writes the file.
  auto record_usage = [&](bool save) -> std::optional<std::vector<roommate::server::UserTraffic>> {
    auto traffic = traffic_now();
    if (!traffic) {
      return std::nullopt;
    }
    std::lock_guard lock(usage_mutex);
    usage.add(*traffic, roommated::month_of(std::time(nullptr)));
    if (save && !cfg.usage.empty()) {
      const bool ok = roommated::save_usage(cfg.usage, usage.file());
      if (!ok && !usage_save_failed) {
        std::fprintf(stderr, "warning: cannot write %s; traffic counts are not kept across restarts\n",
                     cfg.usage.c_str());
      }
      usage_save_failed = !ok;
    }
    return traffic;
  };

  std::unique_ptr<roommated::ControlServer> control;
  if (!cfg.control.empty()) {
    auto started = roommated::ControlServer::start(cfg.control, [&](std::string_view request) -> std::string {
      std::expected<std::size_t, std::string> r;
      if (request == "ping") {
        return "ok";
      } else if (request == "status") {
        auto traffic = record_usage(false);
        if (!traffic) {
          return "error the server did not answer in time";
        }
        const auto s = (*server)->stats();
        std::lock_guard lock(usage_mutex);
        return "ok " + roommated::encode_live(
                           roommated::live_status(started_at, usage.file(), *traffic, s.sessions, s.streams_open));
      } else if (request == "reload users") {
        r = reload(true, false, false);
      } else if (request == "reload catalog") {
        r = reload(false, true, false);
      } else if (request == "reload all") {
        r = reload(true, true, true);
      } else {
        return "error unknown request";
      }
      return r ? "ok closed=" + std::to_string(*r) : "error " + r.error();
    });
    if (started) {
      control = std::move(*started);
    } else {
      std::fprintf(stderr,
                   "warning: control socket %s: %s; commands cannot apply changes, use 'systemctl reload "
                   "roommated'\n",
                   cfg.control.c_str(), started.error().c_str());
    }
  }

  std::thread signals([&] {
    for (;;) {
      int sig = 0;
      if (sigwait(&sigs, &sig) != 0) {
        continue;
      }
      if (sig == SIGHUP) {
        (void)reload(true, true, true);
        (void)record_usage(true);
        continue;
      }
      (void)record_usage(true);
      (*server)->stop();
      return;
    }
  });

  std::mutex stats_mutex;
  std::condition_variable stats_cv;
  bool stats_done = false;
  std::thread stats_thread([&] {
    if (cfg.stats_interval_s == 0) {
      return;
    }
    const auto sink = roommated::make_log_sink(level, format);
    std::unique_lock lock(stats_mutex);
    while (!stats_cv.wait_for(lock, std::chrono::seconds(cfg.stats_interval_s), [&] { return stats_done; })) {
      const auto s = (*server)->stats();
      const roommate::log::LogField fields[] = {
          {roommate::log::Field::sessions, s.sessions},
          {roommate::log::Field::bytes_in, s.tun_bytes_in},
          {roommate::log::Field::bytes_out, s.tun_bytes_out},
          {roommate::log::Field::dropped, s.dropped + s.dropped_policy},
          {roommate::log::Field::accepted, s.reality_accepted},
          {roommate::log::Field::relayed, s.reality_relayed},
          {roommate::log::Field::rejected, s.logins_rejected},
          {roommate::log::Field::padding, s.shaping_padding},
          {roommate::log::Field::streams, s.streams},
          {roommate::log::Field::streams_refused, s.streams_refused},
          {roommate::log::Field::memory_kb, rss_kb()},
      };
      sink(roommate::log::Level::info, roommate::log::Event::server_stats, fields);
    }
  });

  std::thread usage_thread([&] {
    std::unique_lock lock(stats_mutex);
    while (!stats_cv.wait_for(lock, std::chrono::seconds(60), [&] { return stats_done; })) {
      lock.unlock();
      (void)record_usage(true);
      lock.lock();
    }
  });

  auto status = (*server)->run();
  {
    std::lock_guard lock(stats_mutex);
    stats_done = true;
  }
  stats_cv.notify_all();
  stats_thread.join();
  usage_thread.join();
  if (!status) {
    pthread_kill(signals.native_handle(), SIGTERM);
  }
  signals.join();
  return status ? exit_ok : exit_runtime;
}

int main(int argc, char** argv) {
  // The forced command may name the configuration (`roommated -c FILE remote`): the key's owner chose it.
  const bool with_config = argc == 4 && std::strcmp(argv[1], "-c") == 0;
  if ((argc == 2 || with_config) && std::strcmp(argv[argc - 1], "remote") == 0) {
    const char* line = std::getenv("SSH_ORIGINAL_COMMAND");
    if (line == nullptr || *line == '\0') {
      std::fprintf(stderr, "error: this key may only run roommated commands, and none was given\n");
      return exit_usage;
    }
    auto words = roommated::split_command(line);
    if (!words) {
      std::fprintf(stderr, "error: %s\n", words.error().c_str());
      return exit_usage;
    }
    if (*words == std::vector<std::string>{"id", "-u"}) {
      std::printf("%u\n", static_cast<unsigned>(::geteuid()));
      return exit_ok;
    }
    auto args = roommated::remote_args(*words);
    if (!args) {
      std::fprintf(stderr, "error: %s\n", args.error().c_str());
      return exit_usage;
    }
    roommated::set_limited_key();
    std::vector<char*> run_argv{argv[0]};
    if (with_config) {
      run_argv.push_back(argv[1]);
      run_argv.push_back(argv[2]);
    }
    for (auto& a : *args) {
      run_argv.push_back(a.data());
    }
    run_argv.push_back(nullptr);
    return run_main(static_cast<int>(run_argv.size() - 1), run_argv.data());
  }
  return run_main(argc, argv);
}
