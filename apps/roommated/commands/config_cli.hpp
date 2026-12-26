#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "machine/cover_check.hpp"

namespace roommated {

// Looks at the website REALITY is to show (check_cover); tests give their own.
using CoverCheck = std::function<CoverVerdict(const std::string& host, std::uint16_t port, const std::string& name)>;
// `roommated config`
int config_command(const std::filesystem::path& config_path, int argc, char** argv,
                   const CoverCheck& check = check_cover);

}
