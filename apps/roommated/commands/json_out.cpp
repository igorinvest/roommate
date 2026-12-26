#include "commands/json_out.hpp"

#include <cstring>

namespace roommated::json {

AppliedDoc applied_doc(const Applied& a) { return {a.state, a.closed, a.text}; }

int fail(std::string key, std::string message, int code) {
  print(ErrorDoc{{std::move(key), std::move(message), {}}});
  return code;
}

int fail(const roommate::app::AppError& e, int code) {
  print(ErrorDoc{{e.where, e.what, e.file}});
  return code;
}

bool take_flag(int& argc, char** argv) {
  bool found = false;
  int out = 0;
  for (int i = 0; i < argc; ++i) {
    if (std::strcmp(argv[i], "--json") == 0) {
      found = true;
    } else {
      argv[out++] = argv[i];
    }
  }
  argc = out;
  return found;
}

}
