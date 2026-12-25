#include "proc.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>

namespace roommate::app {

namespace {

std::vector<char*> args_of(const std::vector<std::string>& argv) {
  std::vector<char*> args;
  for (const auto& a : argv) {
    args.push_back(const_cast<char*>(a.c_str()));
  }
  args.push_back(nullptr);
  return args;
}

int wait_for(pid_t pid) {
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return -1;
    }
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

}

std::string join(const std::vector<std::string>& argv) {
  std::string s;
  for (const auto& a : argv) {
    s += (s.empty() ? "" : " ") + a;
  }
  return s;
}

int run(const std::vector<std::string>& argv) {
  if (argv.empty()) {
    return -1;
  }
  auto args = args_of(argv);
  const pid_t pid = ::fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    ::dup2(2, 1);
    ::execvp(args[0], args.data());
    ::_exit(127);
  }
  return wait_for(pid);
}

std::optional<std::string> capture(const std::vector<std::string>& argv) {
  auto r = capture_any(argv);
  if (!r || r->code != 0) {
    return std::nullopt;
  }
  return std::move(r->out);
}

std::optional<Captured> capture_any(const std::vector<std::string>& argv) {
  if (argv.empty()) {
    return std::nullopt;
  }
  int fds[2];
  if (::pipe(fds) != 0) {
    return std::nullopt;
  }
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  auto args = args_of(argv);
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(fds[0]);
    ::close(fds[1]);
    return std::nullopt;
  }
  if (pid == 0) {
    ::dup2(fds[1], 1);
    const int null = ::open("/dev/null", O_WRONLY);
    if (null >= 0) {
      ::dup2(null, 2);
    }
    ::execvp(args[0], args.data());
    ::_exit(127);
  }
  ::close(fds[1]);
  std::string out;
  char buf[4096];
  for (;;) {
    const auto n = ::read(fds[0], buf, sizeof(buf));
    if (n > 0) {
      out.append(buf, static_cast<std::size_t>(n));
    } else if (n == 0 || errno != EINTR) {
      break;
    }
  }
  ::close(fds[0]);
  const int code = wait_for(pid);
  if (code == 127 || code < 0) {
    return std::nullopt;
  }
  return Captured{code, std::move(out)};
}

}
