#include "authority.hpp"

#include <sys/socket.h>

#include <array>
#include <csignal>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace roommate::service {

namespace {

constexpr const char* pkcheck = "/usr/bin/pkcheck";

const char* action(Right r) { return r == Right::use ? "org.roommate.vpn.use" : "org.roommate.vpn.administer"; }

std::uint64_t start_time(pid_t pid) {
  std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  // The program's name comes second and may hold anything, also ") ".
  const auto name_end = text.rfind(')');
  if (name_end == std::string::npos) {
    return 0;
  }
  std::istringstream fields(text.substr(name_end + 1));
  std::string skipped;
  for (int i = 3; i < 22; ++i) {
    fields >> skipped;
  }
  std::uint64_t out = 0;
  fields >> out;
  return fields ? out : 0;
}

}

std::optional<Peer> Peer::of(const uv_pipe_t& connection) {
  uv_os_fd_t fd = -1;
  if (uv_fileno(reinterpret_cast<const uv_handle_t*>(&connection), &fd) != 0) {
    return std::nullopt;
  }
  ucred cred{};
  socklen_t size = sizeof(cred);
  if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0 || cred.pid <= 0) {
    return std::nullopt;
  }
  Peer p;
  p.user = std::to_string(cred.uid);
  p.process = cred.pid;
  p.started = start_time(cred.pid);
  return p.started != 0 ? std::optional(p) : std::nullopt;
}

// Every request is checked when it comes.
bool open_to_users(uv_pipe_t& listener) { return uv_pipe_chmod(&listener, UV_READABLE | UV_WRITABLE) == 0; }

const char* refusal(Right right) {
  return right == Right::use ? "Only the person signed in at this computer's screen can use Roommate."
                             : "This needs an administrator's password.";
}

struct PermissionCheck::Question {
  // The process that asks; nothing once it has ended, when another one may get its number.
  std::shared_ptr<std::optional<pid_t>> running = std::make_shared<std::optional<pid_t>>();
};

namespace {

struct Process {
  uv_process_t handle{};
  std::weak_ptr<PermissionCheck::Answer> answer;
  std::shared_ptr<std::optional<pid_t>> running;
};

}

PermissionCheck::PermissionCheck() : question_(std::make_unique<Question>()) {}

std::unique_ptr<PermissionCheck> PermissionCheck::start(core::Loop& loop, const Peer& peer, Right right, const Tell&,
                                                        Answer answer) {
  std::unique_ptr<PermissionCheck> check(new PermissionCheck);
  check->answer_ = std::make_shared<Answer>(std::move(answer));
  const auto say_later = [&](bool allowed) {
    loop.post([weak = std::weak_ptr(check->answer_), allowed] {
      if (const auto say = weak.lock()) {
        (*say)(allowed);
      }
    });
  };
  if (peer.user == "0") {
    say_later(true);
    return check;
  }
  const auto subject = std::to_string(peer.process) + ',' + std::to_string(peer.started) + ',' + peer.user;
  std::vector<std::string> args{pkcheck, "--action-id", action(right), "--process", subject};
  if (right == Right::administer) {
    args.emplace_back("--allow-user-interaction");
  }
  std::vector<char*> argv;
  for (auto& a : args) {
    argv.push_back(a.data());
  }
  argv.push_back(nullptr);

  auto process = std::make_unique<Process>();
  process->answer = check->answer_;
  process->running = check->question_->running;
  process->handle.data = process.get();
  uv_process_options_t options{};
  options.file = pkcheck;
  options.args = argv.data();
  options.exit_cb = [](uv_process_t* handle, std::int64_t status, int signal) {
    auto* self = static_cast<Process*>(handle->data);
    self->running->reset();
    if (const auto say = self->answer.lock()) {
      (*say)(status == 0 && signal == 0);
    }
    uv_close(reinterpret_cast<uv_handle_t*>(handle), [](uv_handle_t* h) { delete static_cast<Process*>(h->data); });
  };
  auto* raw = process.release();
  if (uv_spawn(loop.native(), &raw->handle, &options) == 0) {
    *check->question_->running = raw->handle.pid;
  } else {
    uv_close(reinterpret_cast<uv_handle_t*>(&raw->handle),
             [](uv_handle_t* h) { delete static_cast<Process*>(h->data); });
    say_later(false);
  }
  return check;
}

bool PermissionCheck::confirm(const Peer&, const std::string&) { return false; }

PermissionCheck::~PermissionCheck() {
  if (const auto& running = *question_->running) {
    (void)uv_kill(*running, SIGTERM);
  }
}

}
