#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "config/config.hpp"

namespace roommated {

using Say = std::function<void(const std::string&)>;

// Connects to the running server the way a device and a visitor do. Returns the number of problems.
int self_test(const DaemonConfig& cfg, const std::vector<User>& users, std::chrono::seconds wait, const Say& say,
              const std::string& domain = {});
int selftest_command(const std::filesystem::path& config_path, int argc, char** argv);

}
