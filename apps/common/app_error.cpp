#include "app_error.hpp"

#include <cstdio>

namespace roommate::app {

std::string AppError::text() const {
  std::string s;
  for (const auto* part : {&file, &where}) {
    if (!part->empty()) {
      s += *part + ": ";
    }
  }
  return s + what;
}

void report(const AppError& e) { std::fprintf(stderr, "error: %s\n", e.text().c_str()); }

}
