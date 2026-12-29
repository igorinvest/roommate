#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <string>

#include "control_socket.hpp"
#include "controller.hpp"
#include "core/io/loop.hpp"

namespace roommate::service {

// The whole service. It works while the loop runs.
class Daemon {
public:
  struct Paths {
    // The socket or pipe for the app.
    std::filesystem::path socket;
    // What to undo after a crash.
    std::filesystem::path network_state;
    std::filesystem::path profile;
  };

  static std::expected<std::unique_ptr<Daemon>, std::string> start(core::Loop& loop, const Paths& paths);
  Daemon(const Daemon&) = delete;
  Daemon& operator=(const Daemon&) = delete;

private:
  Daemon(core::Loop& loop, const Paths& paths);
  std::vector<std::string> answer(const Request& r);

  std::unique_ptr<ControlSocket> socket_;
  Controller controller_;
};

}
