#pragma once

#include <optional>
#include <string>
#include <vector>

namespace roommate::app {

// Runs a program without a shell. Its output goes to stderr. Returns the exit code, 128 + signal
// when it was killed, or -1 when it could not start.
int run(const std::vector<std::string>& argv);

// Runs a program without a shell and returns its stdout; nullopt when it fails or exits non-zero.
std::optional<std::string> capture(const std::vector<std::string>& argv);

// As capture, with the exit code, whatever it is; nullopt only when the program could not run.
struct Captured {
  int code = 0;
  std::string out;
};
std::optional<Captured> capture_any(const std::vector<std::string>& argv);

std::string join(const std::vector<std::string>& argv);

}
