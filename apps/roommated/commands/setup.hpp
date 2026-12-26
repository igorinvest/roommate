#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "config/config.hpp"
#include "machine/machine.hpp"

namespace roommated {

// `roommated setup`: makes the files the server needs that are not there yet, with keys and a hidden
// path of its own. It asks nothing, and never changes a file that is there or another program's
// configuration. The package runs it when it is installed.
//
// It ends with what it did and what it advises, in words: see setup_report.
int setup_command(const std::filesystem::path& config_path, const Look& look = this_machine());

// The starting server.toml: the template with new keys, a client network that no other uses, and ways in on
// the port `machine` found: WebSocket and QUIC, or REALITY with the website that is there.
std::string first_config(const std::filesystem::path& config_path, const Machine& machine);

// What setup did (each line something it made or chose, and why) and what it advises the operator to do.
struct SetupReport {
  std::vector<std::string> did;
  std::vector<std::string> advice;
};
SetupReport setup_report(const Machine& machine, const std::vector<std::string>& services);

// The first of 10.66.0.0/24, 10.67.0.0/24 ... that overlaps none of `networks`.
std::optional<roommate::core::Ipv4Prefix> free_pool(const std::vector<roommate::core::Ipv4Prefix>& networks);

}
