#pragma once

#include <string>

namespace roommate::app {

// The one error type of the command-line tools: which file, where in it (a setting such as
// tunnel.pool, a line number, or empty), and what is wrong.
struct AppError {
  std::string file;
  std::string where;
  std::string what;

  std::string text() const;
};

// Prints "error: FILE: WHERE: WHAT" to stderr, leaving out empty parts.
void report(const AppError& e);

}
