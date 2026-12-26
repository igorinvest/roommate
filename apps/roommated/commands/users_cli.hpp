#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "config/config.hpp"

namespace roommated {

int users_command(const std::filesystem::path& config_path, int argc, char** argv);

User make_user(const std::string& name);
std::string render_users(const std::vector<User>& users);
// The way in a link starts with. The client learns the others from the server when it connects.
enum class Via { any, reality, ws };

// What the server tells clients about its ways in.
roommate::core::proto::Ways offered_ways(const DaemonConfig& cfg);

std::expected<std::string, AppError> client_config(const DaemonConfig& cfg, const User& u, const std::string& server,
                                                   Via via = Via::any);

// Whether the links users have stop working when `before` becomes `after`.
bool links_break(const DaemonConfig& before, const DaemonConfig& after);

}
