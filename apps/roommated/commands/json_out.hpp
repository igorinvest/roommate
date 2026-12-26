#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include <glaze/glaze.hpp>

#include "admin/json.hpp"

#include "app_error.hpp"
#include "service/control.hpp"

namespace roommated::json {

using roommate::admin::AppliedDoc;
using roommate::admin::ErrorBody;
using roommate::admin::ErrorDoc;

AppliedDoc applied_doc(const Applied& a);

template <typename T>
void print(const T& value) {
  std::string s;
  (void)glz::write_json(value, s);
  s += '\n';
  std::fputs(s.c_str(), stdout);
  std::fflush(stdout);
}

// Prints {"error": {...}} on stdout and returns `code`, the exit code the command would use
// without --json.
int fail(std::string key, std::string message, int code);
int fail(const roommate::app::AppError& e, int code);

// Takes --json out of argv (in place) and says whether it was there.
bool take_flag(int& argc, char** argv);

}
