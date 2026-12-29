#define TOML_EXCEPTIONS 0
#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <toml++/toml.hpp>

#include "app_error.hpp"
#include "client/client.hpp"
#include "client/profile/import_link.hpp"
#include "client/profile/profile.hpp"
#include "client/servers/several_servers.hpp"
#include "core/base/base64.hpp"
#include "core/transport/transport.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "messages.hpp"
#include "thread_packet_flow.hpp"
#if defined(__APPLE__)
#include "platform/macos/client_net.hpp"
namespace plat = roommate::platform::mac;
#else
#include "platform/linux/client_net.hpp"
namespace plat = roommate::platform::lnx;
#endif

namespace {

using roommate::app::exit_auth;
using roommate::app::exit_config;
using roommate::app::exit_gave_up;
using roommate::app::exit_ok;
using roommate::app::exit_runtime;
using roommate::app::exit_usage;

using roommate::log::Event;
using roommate::log::Field;
using roommate::log::Level;

std::mutex out_mutex;
bool verbose = false;

void line(const std::string& s) {
  std::lock_guard lock(out_mutex);
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
  localtime_r(&now, &tm);
  char ts[32];
  std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
  std::fprintf(stderr, "%s %s\n", ts, s.c_str());
}

std::string mib(std::int64_t bytes) {
  char b[32];
  std::snprintf(b, sizeof(b), "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  return b;
}

// ": why the connection closed", in words.
std::string closed_words(std::span<const roommate::log::LogField> fields) {
  std::int64_t why = 0;
  std::int64_t detail = 0;
  for (const auto& f : fields) {
    if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
      (f.key == Field::reason ? why : detail) = *i;
    }
  }
  const auto words =
      roommate::client::close_text(static_cast<roommate::client::WsClose>(why), static_cast<int>(detail));
  return words.empty() ? "" : ": " + words;
}

void log_sink(Level level, Event e, std::span<const roommate::log::LogField> fields) {
  if (level == Level::debug && !verbose) {
    return;
  }
  std::string s = roommate::app::event_text(e);
  if (e == Event::client_disconnected) {
    s += closed_words(fields);
  }
  for (const auto& f : fields) {
    if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
      if (f.key == Field::addr) {
        s += ' ' + roommate::core::Ipv4{static_cast<std::uint32_t>(*i)}.str();
      } else if (f.key == Field::delay_ms) {
        s += " in " + std::to_string(*i) + " ms";
      } else if (f.key == Field::attempt) {
        s += " (attempt " + std::to_string(*i) + ')';
      } else if (e == Event::client_stats) {
        switch (f.key) {
          case Field::bytes_in:
            s += " received " + mib(*i);
            break;
          case Field::bytes_out:
            s += ", sent " + mib(*i);
            break;
          case Field::padding:
            s += ", padding " + mib(*i);
            break;
          case Field::dropped:
            s += ", dropped " + std::to_string(*i);
            break;
          case Field::reconnects:
            s += ", reconnects " + std::to_string(*i);
            break;
          case Field::transport:
            s += *i == static_cast<std::int64_t>(roommate::core::transport::Use::quic) ? ", transport quic"
                                                                                       : ", transport tcp";
            break;
          default:
            break;
        }
      } else if (verbose) {
        s += std::string(" ") + roommate::app::field_name(f.key) + '=' + std::to_string(*i);
      }
    }
  }
  line(s);
}

int usage() {
  std::fprintf(stderr,
               "usage: roommate up [-c CONFIG]... [--order FILE] [--via reality|websocket] [-v]\n"
               "       roommate services [-c CONFIG]\n  "
               "     roommate cleanup [-c CONFIG]\n"
               "       roommate import LINK [-c CONFIG] [--force]\n");
  return exit_usage;
}

struct Config {
  roommate::client::Profile profile;
  roommate::client::ClientSettings settings;
  bool shaping = false;
  std::string interface = "roommate0";
#if defined(__APPLE__)
  std::filesystem::path state = "/var/run/roommate/state";
#else
  std::filesystem::path state = "/run/roommate/state";
#endif
};

const char* problem_text(roommate::client::ProfileProblem p) {
  using roommate::client::ProfileProblem;
  switch (p) {
    case ProfileProblem::syntax:
      return "not valid TOML";
    case ProfileProblem::required:
      return "required";
    case ProfileProblem::wrong_type:
      return "wrong type of value";
    case ProfileProblem::out_of_range:
      return "out of range";
    case ProfileProblem::not_a_choice:
      return "not one of the allowed values";
    case ProfileProblem::bad_format:
      return "malformed";
  }
  return "invalid";
}

const char* choices_of(const std::string& key) {
  if (key == "reality") {
    return " (or [websocket]: the way in to start with)";
  }
  if (key == "way") {
    return " (reality or websocket)";
  }
  if (key == "routing") {
    return " (listed or full)";
  }
  if (key == "dns") {
    return " (server or keep)";
  }
  if (key == "reality.shaping") {
    return " (reality or off)";
  }
  if (key == "data_path") {
    return " (auto, packet or stream)";
  }
  if (key == "reality.port" || key == "websocket.port") {
    return " (1-65535)";
  }
  if (key == "token") {
    return " (32 characters)";
  }
  if (key == "secret" || key == "reality.public_key") {
    return " (32 bytes in base64)";
  }
  if (key == "reality.short_id") {
    return " (up to 16 hex digits)";
  }
  return "";
}

std::expected<Config, roommate::app::AppError> parse_config(const std::string& text, const std::string& source,
                                                            std::optional<roommate::client::Way> via = std::nullopt,
                                                            const std::optional<std::string>& ways = std::nullopt) {
  auto profile = roommate::client::parse_profile(text);
  if (!profile) {
    const auto& e = profile.error();
    const std::string where =
        e.problem == roommate::client::ProfileProblem::syntax ? "line " + std::to_string(e.line) : e.key;
    return std::unexpected(
        roommate::app::AppError{source, where, std::string(problem_text(e.problem)) + choices_of(e.key)});
  }
  if (ways) {
    (void)roommate::client::use_ways(*profile, *ways);
  }
  if (via) {
    const auto known = profile->ways();
    if (std::find(known.begin(), known.end(), *via) == known.end()) {
      return std::unexpected(
          roommate::app::AppError{source, "",
                                  std::string("the server has not offered ") + roommate::client::way_name(*via) +
                                      (ways ? "" : "; connect once without --via to learn its ways in")});
    }
    profile->way = via;
  }
  Config c;
  c.settings = roommate::client::settings_from(*profile);
  c.shaping = profile->chosen() == roommate::client::Way::reality && profile->reality->shaping;
  if (!profile->interface.empty()) {
    c.interface = profile->interface;
  }
  if (!profile->state_file.empty()) {
    c.state = profile->state_file;
  }
  c.profile = std::move(*profile);
  return c;
}

// Where the ways in the server told about are kept: next to the configuration.
std::filesystem::path ways_path(std::filesystem::path config) { return config.replace_extension(".ways.toml"); }

std::expected<Config, roommate::app::AppError> load(const std::filesystem::path& path,
                                                    std::optional<roommate::client::Way> via = std::nullopt) {
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0) {
    return std::unexpected(roommate::app::AppError{path.string(), "", "cannot read the file"});
  }
  if ((st.st_mode & 077) != 0) {
    return std::unexpected(roommate::app::AppError{path.string(), "", "must not be readable by others (chmod 600)"});
  }
  auto text = roommate::app::read_file(path);
  if (!text) {
    return std::unexpected(roommate::app::AppError{path.string(), "", "cannot read the file"});
  }
  return parse_config(*text, path.string(), via, roommate::app::read_file(ways_path(path)));
}

[[maybe_unused]] constexpr const char* tag = "roommate";

void cleanup(const std::filesystem::path& state) {
#if defined(__APPLE__)
  (void)plat::cleanup_from_state(state, tag);
#else
  (void)plat::cleanup_from_state(state);
#endif
}

std::shared_ptr<roommate::client::PacketIO> make_packets(const std::string& name) {
#if defined(__APPLE__)
  (void)name;
  return std::make_shared<plat::ClientPacketIO>();
#else
  return std::make_shared<plat::ClientPacketIO>(name);
#endif
}

std::shared_ptr<roommate::client::NetworkSettings> make_network(std::shared_ptr<roommate::platform::StateFile> state) {
#if defined(__APPLE__)
  return std::make_shared<plat::ClientNetwork>(std::move(state), tag);
#else
  return std::make_shared<plat::ClientNetwork>(std::move(state));
#endif
}

bool parse_routes(const std::string& list, std::vector<roommate::core::capsule::IpRange>& out) {
  std::size_t pos = 0;
  while (pos <= list.size()) {
    auto comma = list.find(',', pos);
    auto item = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
    auto p = roommate::core::Prefix::parse(item);
    if (!p) {
      return false;
    }
    out.push_back({p->network(), p->last(), 0});
    if (comma == std::string::npos) {
      break;
    }
    pos = comma + 1;
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
  return !out.empty();
}

}

namespace {

// Keeps what the server told in a file next to the configuration, with the owner of that.
void keep(const std::filesystem::path& config, const std::filesystem::path& file, const std::string& text) {
  struct stat st{};
  if (roommate::app::read_file(file) != text &&
      (::stat(config.c_str(), &st) != 0 || !roommate::app::write_file_atomic(file, text, 0600, st.st_uid, st.st_gid))) {
    line("warning: cannot write " + file.string());
  }
}

std::filesystem::path list_path(std::filesystem::path config) { return config.replace_extension(".list.json"); }

std::shared_ptr<roommate::core::TrafficShaping> shaping_for(const Config& cfg) {
  return cfg.shaping && cfg.settings.reality
             ? roommate::core::make_shaping_reality(roommate::core::shaping_params(cfg.settings.reality->public_key))
             : nullptr;
}

int exit_code(const roommate::core::Status& ended) {
  if (ended) {
    return exit_ok;
  }
  switch (ended.error()) {
    case roommate::core::Errc::auth_failed:
      return exit_auth;
    case roommate::core::Errc::gave_up:
      return exit_gave_up;
    default:
      return exit_runtime;
  }
}

sigset_t block_signals() {
  sigset_t sigs;
  sigemptyset(&sigs);
  for (const int sig : {SIGINT, SIGTERM, SIGUSR1, SIGHUP, SIGCONT}) {
    sigaddset(&sigs, sig);
  }
  pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
  std::signal(SIGPIPE, SIG_IGN);
  return sigs;
}

// The numbers of the servers, 0 for the first -c, the first one to use first. One with a "-" behind it does not take
// over from others.
void arrange(roommate::client::SeveralServers& servers, const std::filesystem::path& order, std::size_t count) {
  std::istringstream in(roommate::app::read_file(order).value_or(""));
  std::vector<std::size_t> sequence;
  std::vector<bool> takes_over(count, true);
  for (std::string word; in >> word;) {
    const auto server = static_cast<std::size_t>(word[0] - '0');
    sequence.push_back(server);
    if (server < count && word.ends_with('-')) {
      takes_over[server] = false;
    }
  }
  servers.arrange(std::move(sequence), std::move(takes_over));
}

int up_several(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& order) {
  namespace client = roommate::client;
  namespace proto = roommate::core::proto;
  std::vector<Config> configs;
  for (const auto& path : paths) {
    auto cfg = load(path);
    if (!cfg) {
      line("error: " + cfg.error().text());
      return exit_config;
    }
    configs.push_back(std::move(*cfg));
  }
  const auto& own = configs.front();
  std::error_code ec;
  std::filesystem::create_directories(own.state.parent_path(), ec);
  const int lock = ::open((own.state.string() + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) {
    line("error: another roommate client is running with " + own.state.string());
    return exit_runtime;
  }
  if (std::filesystem::exists(own.state)) {
    cleanup(own.state);
  }
  const auto sigs = block_signals();
  auto state = std::make_shared<roommate::platform::StateFile>(own.state);
  client::Platform platform;
  platform.packets = make_packets(own.interface);
  platform.network = make_network(state);
  platform.watch = std::make_shared<plat::ClientNetWatch>();
  std::vector<client::ServerSetup> servers;
  for (std::size_t i = 0; i < configs.size(); ++i) {
    client::ServerSetup s;
    s.settings = configs[i].settings;
    s.shaping = shaping_for(configs[i]);
    s.protect = std::make_shared<plat::ClientProtect>(state);
    s.everything = configs[i].profile.offers && configs[i].profile.offers->everything;
    if (const auto text = roommate::app::read_file(list_path(paths[i]))) {
      if (const auto told = proto::decode(*text); told && std::holds_alternative<proto::CatalogReply>(*told)) {
        s.list = std::get<proto::CatalogReply>(*told);
      }
    }
    servers.push_back(std::move(s));
  }
  client::SeveralCallbacks cb;
  cb.on_status = [](const client::StatusInfo& s) {
    static constexpr const char* words[] = {"", "connecting", "connected", "reconnecting", "stopped"};
    line(std::string("all: ") + words[static_cast<int>(s.state)]);
  };
  cb.on_server = [](std::size_t i, const client::StatusInfo& s) {
    static constexpr const char* words[] = {"", "connecting", "connected", "reconnecting", "stopped"};
    line("server " + std::to_string(i) + ": " + words[static_cast<int>(s.state)] + ' ' + std::to_string(s.attempt));
  };
  cb.on_list = [&](std::size_t i, const proto::CatalogReply& list) {
    keep(paths[i], list_path(paths[i]), proto::encode(list));
    line("server " + std::to_string(i) + ": list");
  };
  cb.on_ways = [&](std::size_t i, const proto::Ways& told) {
    if (const auto text = client::learned_ways(told, configs[i].profile)) {
      keep(paths[i], ways_path(paths[i]), *text);
    }
  };
  cb.log = [](std::size_t, Level level, Event e, std::span<const roommate::log::LogField> fields) {
    log_sink(level, e, fields);
  };
  auto made = client::SeveralServers::create(std::move(servers), platform, std::move(cb));
  if (!made) {
    line(std::string("error: ") + roommate::app::errc_text(made.error()));
    return exit_config;
  }
  auto& all = **made;
  if (!order.empty()) {
    arrange(all, order, configs.size());
  }
  std::thread signals([&] {
    for (;;) {
      int sig = 0;
      sigwait(&sigs, &sig);
      if (sig == SIGCONT) {
        all.woke();
      } else if (sig == SIGHUP) {
        for (std::size_t i = 0; i < paths.size(); ++i) {
          if (auto fresh = load(paths[i])) {
            all.select(i, fresh->settings.services);
          }
        }
        if (!order.empty()) {
          arrange(all, order, paths.size());
        }
      } else {
        if (sig != SIGUSR1) {
          all.stop();
        }
        return;
      }
    }
  });
  const auto ended = all.run();
  pthread_kill(signals.native_handle(), SIGUSR1);
  signals.join();
  cleanup(own.state);
  return exit_code(ended);
}

}

int import_profile(const std::string& link, const std::filesystem::path& path, bool force) {
  auto text = roommate::client::import_link::parse(link);
  if (!text) {
    line("error: not a Roommate VPN import link (it starts with " + std::string(roommate::client::import_link::prefix) +
         ")");
    return exit_config;
  }
  auto check = parse_config(*text, "the link");
  if (!check) {
    line("error: " + check.error().text());
    return exit_config;
  }
  std::error_code ec;
  if (!force && std::filesystem::exists(path, ec)) {
    line("error: " + path.string() + " exists; pass --force to replace it");
    return exit_config;
  }
  if (path.has_parent_path() && !std::filesystem::exists(path.parent_path(), ec)) {
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::permissions(path.parent_path(), std::filesystem::perms::owner_all, ec);
  }
  if (!roommate::app::write_file_atomic(path, *text, 0600, ::geteuid(), ::getegid())) {
    line("error: cannot write " + path.string());
    return exit_config;
  }
  // Another profile: what an earlier server told does not apply.
  std::filesystem::remove(ways_path(path), ec);
  line("imported the profile for " + check->settings.server + " into " + path.string());
  return exit_ok;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    return usage();
  }
  const std::string cmd = argv[1];
  std::filesystem::path config_path =
      std::filesystem::path(std::getenv("HOME") ? std::getenv("HOME") : "/root") / ".config/roommate/client.toml";
  std::string test_routes;
  std::optional<roommate::client::Way> via;
  if (cmd == "import") {
    std::string link;
    bool force = false;
    for (int i = 2; i < argc; ++i) {
      const std::string a = argv[i];
      if ((a == "-c" || a == "--config") && i + 1 < argc) {
        config_path = argv[++i];
      } else if (a == "--force") {
        force = true;
      } else if (link.empty() && !a.starts_with("-")) {
        link = a;
      } else {
        return usage();
      }
    }
    if (link.empty()) {
      return usage();
    }
    return import_profile(link, config_path, force);
  }
  std::vector<std::filesystem::path> configs;
  std::filesystem::path order;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
    if ((a == "-c" || a == "--config") && i + 1 < argc) {
      config_path = argv[++i];
      configs.push_back(config_path);
    } else if (a == "--order" && i + 1 < argc && cmd == "up") {
      order = argv[++i];
    } else if (a == "-v") {
      verbose = true;
    } else if (a == "--test-routes" && i + 1 < argc) {
      test_routes = argv[++i];
    } else if (a == "--via" && i + 1 < argc && cmd == "up") {
      via = roommate::client::way_from(argv[++i]);
      if (!via) {
        return usage();
      }
    } else {
      return usage();
    }
  }
  if (configs.size() > 1) {
    return cmd == "up" && test_routes.empty() && !via ? up_several(configs, order) : usage();
  }
  auto loaded = load(config_path, via);
  if (!loaded) {
    line("error: " + loaded.error().text());
    return exit_config;
  }
  Config& cfg = *loaded;
  const bool list_services = cmd == "services";
  if (cmd != "up" && cmd != "cleanup" && !list_services) {
    return usage();
  }
  int lock_fd = -1;
  if (!list_services) {
    std::error_code ec;
    std::filesystem::create_directories(cfg.state.parent_path(), ec);
    const auto lock_path = cfg.state.string() + ".lock";
    lock_fd = ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd < 0 || ::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
      line("error: another roommate client is running with " + cfg.state.string());
      return exit_runtime;
    }
  }
  if (cmd == "cleanup") {
    (void)cleanup(cfg.state);
    line("restored");
    return exit_ok;
  }
  cfg.settings.catalog_only = list_services;
  if (!test_routes.empty() && !parse_routes(test_routes, cfg.settings.route_override)) {
    line("error: --test-routes expects CIDR,CIDR,...");
    return exit_usage;
  }
  if (!list_services && std::filesystem::exists(cfg.state)) {
    (void)cleanup(cfg.state);
  }

  const auto sigs = block_signals();
  auto state = std::make_shared<roommate::platform::StateFile>(cfg.state);
  roommate::client::Platform platform;
  if (const char* v = std::getenv("ROOMMATE_TEST_PACKET_FLOW"); v != nullptr && std::string_view(v) == "1") {
    platform.flow = std::make_shared<roommate::app::ThreadPacketFlow>(make_packets(cfg.interface));
    line("test: packets go through PacketFlow");
  } else {
    platform.packets = make_packets(cfg.interface);
  }
  platform.network = make_network(state);
  if (!list_services) {
    platform.protect = std::make_shared<plat::ClientProtect>(state);
  }
  platform.watch = std::make_shared<plat::ClientNetWatch>();
  roommate::client::ClientCallbacks cb;
  cb.log = log_sink;
  cb.on_ways = [&](const roommate::core::proto::Ways& told) {
    if (const auto text = roommate::client::learned_ways(told, cfg.profile)) {
      keep(config_path, ways_path(config_path), *text);
    }
  };
  bool listed_any = false;
  cb.on_catalog = [&](const roommate::core::proto::CatalogReply& c) {
    if (!list_services) {
      return;
    }
    listed_any = true;
    for (const auto& svc : c.services) {
      std::printf("%s\t%s\t%s\n", svc.id.c_str(), svc.name.c_str(), svc.selected ? "on" : "off");
    }
    std::fflush(stdout);
  };
  auto client = roommate::client::Client::create(cfg.settings, platform, cb, shaping_for(cfg));
  if (!client) {
    line(std::string("error: ") + roommate::app::errc_text(client.error()));
    return exit_config;
  }
  std::thread signals([&] {
    for (;;) {
      int sig = 0;
      sigwait(&sigs, &sig);
      if (sig == SIGCONT) {
        (*client)->woke();
        continue;
      }
      if (sig == SIGHUP) {
        if (auto fresh = load(config_path)) {
          (*client)->select(fresh->settings.services);
        } else {
          line("error: " + fresh.error().text());
        }
        continue;
      }
      if (sig != SIGUSR1) {
        (*client)->stop();
      }
      return;
    }
  });
  auto r = (*client)->run();
  pthread_kill(signals.native_handle(), SIGUSR1);
  signals.join();
  if (!list_services) {
    (void)cleanup(cfg.state);
  }
  if (r && list_services && !listed_any) {
    line("error: the server has no catalog");
    return exit_runtime;
  }
  return exit_code(r);
}
