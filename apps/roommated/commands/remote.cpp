#include "commands/remote.hpp"

#include <algorithm>
#include <array>
#include <iterator>

namespace roommated {

namespace {

bool limited = false;

constexpr std::array<std::string_view, 10> path_settings{
    "websocket.listen",   "websocket.cert", "websocket.key",  "routing.catalog", "routing.ranges",
    "routing.sources_ca", "server.users",   "server.control", "server.usage",    "server.certificate"};

constexpr std::array<std::string_view, 8> commands{"user",     "config", "catalog", "status",
                                                   "selftest", "setup",  "reload",  "restart"};

}

bool limited_key() { return limited; }
void set_limited_key() { limited = true; }

bool path_setting(std::string_view dotted) {
  return std::find(path_settings.begin(), path_settings.end(), dotted) != path_settings.end();
}

std::expected<std::vector<std::string>, std::string> remote_args(const std::vector<std::string>& words) {
  std::size_t at = 0;
  if (words.size() >= 2 && words[0] == "sudo" && words[1] == "-n") {
    at = 2;
  }
  if (at >= words.size() || (words[at] != "roommated" && words[at] != "/usr/sbin/roommated")) {
    return std::unexpected("this key may only run roommated commands");
  }
  std::vector<std::string> args(words.begin() + static_cast<std::ptrdiff_t>(at) + 1, words.end());
  if (args.empty() || std::find(commands.begin(), commands.end(), args[0]) == commands.end()) {
    return std::unexpected("this key may only run: roommated user|config|catalog|status|selftest|setup|reload|restart");
  }
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "-c" || args[i] == "--config") {
      return std::unexpected("this key may not choose the configuration file");
    }
  }
  std::vector<std::string> plain;
  std::copy_if(args.begin(), args.end(), std::back_inserter(plain), [](const std::string& a) { return a != "--json"; });
  // config set KEY VALUE [KEY VALUE...]
  if (plain[0] == "config" && plain.size() >= 2 && (plain[1] == "set" || plain[1] == "unset")) {
    for (std::size_t i = 2; i < plain.size(); i += 2) {
      if (path_setting(plain[i])) {
        return std::unexpected("this key may not change settings that name files");
      }
    }
  }
  return args;
}

}
