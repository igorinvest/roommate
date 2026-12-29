#include <csignal>
#include <cstdio>
#include <filesystem>
#include <string_view>

#include "core/io/loop.hpp"
#include "daemon.hpp"

namespace {

// A signal that ends the service.
class EndSignal {
public:
  EndSignal(roommate::core::Loop& loop, int number) : handle_(new uv_signal_t{}) {
    uv_signal_init(loop.native(), handle_);
    handle_->data = &loop;
    uv_signal_start(handle_, [](uv_signal_t* h, int) { static_cast<roommate::core::Loop*>(h->data)->stop(); }, number);
  }
  ~EndSignal() {
    uv_close(reinterpret_cast<uv_handle_t*>(handle_), [](uv_handle_t* h) { delete reinterpret_cast<uv_signal_t*>(h); });
  }
  EndSignal(const EndSignal&) = delete;
  EndSignal& operator=(const EndSignal&) = delete;

private:
  uv_signal_t* handle_;
};

}

int main(int argc, char** argv) {
  // The socket and what to undo after a crash, and the profile.
  std::filesystem::path run = "/run/roommate";
  std::filesystem::path data = "/var/lib/roommate";
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--run-dir" && i + 1 < argc) {
      run = argv[++i];
    } else if (a == "--data-dir" && i + 1 < argc) {
      data = argv[++i];
    } else {
      std::fprintf(stderr, "usage: roommate-service [--run-dir DIR] [--data-dir DIR]\n");
      return 2;
    }
  }
  std::signal(SIGPIPE, SIG_IGN);
  auto loop = roommate::core::Loop::create();
  if (!loop) {
    std::fprintf(stderr, "error: the event loop does not start\n");
    return 1;
  }
  const EndSignal terminated(**loop, SIGTERM);
  const EndSignal interrupted(**loop, SIGINT);
  const auto daemon = roommate::service::Daemon::start(
      **loop, {.socket = run / "service.sock", .network_state = run / "state", .profile = data / "profile.json"});
  if (!daemon) {
    std::fprintf(stderr, "error: %s\n", daemon.error().c_str());
    return 1;
  }
  (*loop)->run();
  return 0;
}
