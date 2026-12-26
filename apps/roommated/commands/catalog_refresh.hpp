#pragma once

#include <filesystem>

#include "config/config.hpp"

namespace roommated {

// `roommated catalog refresh`: downloads the address ranges of network numbers and the sites of community
// lists, saves them and tells the running server. `accept` takes changes that would be held back.
int catalog_refresh_command(const std::filesystem::path& config_path, const DaemonConfig& cfg, bool accept,
                            bool as_json);

}
