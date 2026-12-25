#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "config.hpp"
#include "usage.hpp"

namespace roommated {

// What the running server answers to `status` on the control socket, after "ok ", as one JSON line.
struct LiveUser {
  std::string name;
  unsigned connected = 0;
  Bytes month;
  Bytes total;
};

struct LiveStatus {
  std::int64_t started = 0;
  std::string month;
  std::uint64_t sessions = 0;
  std::uint64_t streams_open = 0;
  std::vector<LiveUser> users;
};

// The live status from the usage book and the server's per-user traffic now.
LiveStatus live_status(std::time_t started, const UsageFile& usage,
                       const std::vector<roommate::server::UserTraffic>& traffic, std::uint64_t sessions,
                       std::uint64_t streams_open);
std::string encode_live(const LiveStatus& s);
std::optional<LiveStatus> decode_live(std::string_view json);

// The ports this configuration needs that another program has, one sentence each.
std::vector<std::string> taken_ports(const DaemonConfig& cfg);

int status_command(const std::filesystem::path& config_path, int argc, char** argv);

}
