#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include <glaze/glaze.hpp>

#include "manager/messages.hpp"

namespace roommate::manager {

// Fields this version does not know are skipped.
inline constexpr glz::opts lenient{.null_terminated = false, .error_on_unknown_keys = false};

template <typename T>
std::string to_json(const T& v) {
  std::string s;
  (void)glz::write_json(v, s);
  return s;
}

ErrorOut error_out(const ManagerError& e);
// For a request that makes no sense.
ErrorOut usage(std::string message);

// Sends the app its events: the answer to each request, and news. May be called from any thread.
class Answers {
public:
  explicit Answers(std::function<void(std::string_view)> event) : event_(std::move(event)) {}

  void news(std::string_view json) const;
  void error(std::uint64_t id, const ErrorOut& e) const;
  void done(std::uint64_t id) const { reply(id, Done{}); }
  template <typename T>
  void reply(std::uint64_t id, const T& result) const {
    news("{\"id\":" + std::to_string(id) + ",\"result\":" + to_json(result) + "}");
  }
  // The result, or what went wrong.
  template <typename T>
  void reply(std::uint64_t id, const Got<T>& result) const {
    if (!result) {
      error(id, error_out(result.error()));
    } else if constexpr (std::is_void_v<T>) {
      done(id);
    } else {
      reply(id, *result);
    }
  }

private:
  std::function<void(std::string_view)> event_;
};

}
