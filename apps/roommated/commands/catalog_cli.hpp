#pragma once

#include <filesystem>

namespace roommated {

// `roommated catalog list|add|refresh`
int catalog_command(const std::filesystem::path& config_path, int argc, char** argv);

}
