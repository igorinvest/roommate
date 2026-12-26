#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "admin/states.hpp"

namespace roommated {

// The local control socket. A command that changed a file the running server reads (users, the
// catalog) sends one line, `reload users`, `reload catalog` or `reload all`, and gets one line
// back: `ok closed=N` (N sessions closed because their user is gone or disabled) or `error TEXT`.
// Only root and the server's own account may use it.
class ControlServer {
public:
  // Gets a request without its newline and returns the reply without one. Called on the socket's
  // own thread, one request at a time.
  using Handler = std::function<std::string(std::string_view request)>;

  // Listens on `path`, replacing a socket file that nothing answers on. The error is for people.
  static std::expected<std::unique_ptr<ControlServer>, std::string> start(const std::filesystem::path& path,
                                                                          Handler handler);
  ~ControlServer();
  ControlServer(const ControlServer&) = delete;
  ControlServer& operator=(const ControlServer&) = delete;

  struct Impl;

private:
  explicit ControlServer(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

struct ControlReply {
  enum class Kind : std::uint8_t { replied, not_running, denied, no_answer, failed };
  Kind kind = Kind::failed;
  // The reply line for `replied`; what went wrong for `failed`.
  std::string line;
};

ControlReply ask_server(const std::filesystem::path& path, std::string_view request,
                        std::chrono::milliseconds timeout = std::chrono::seconds(10));

// After a command saved a change: asks the running server to reload `what` (users, catalog or
// all) and says how that went, in words for the person who ran the command, such as "applied,
// 1 session closed". `ok` is false when the server did not take the change.
struct Applied {
  bool ok = false;
  std::string text;
  // For programs.
  roommate::admin::ApplyState state = roommate::admin::ApplyState::unreachable;
  long closed = 0;
};

Applied apply_change(const std::filesystem::path& control, std::string_view what);

}
