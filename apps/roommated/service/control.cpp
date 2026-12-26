#include "service/control.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <thread>

namespace roommated {

namespace {

constexpr std::size_t max_line = 256;
// Replies can be longer than requests: `status` lists every user.
constexpr std::size_t max_reply = 4u << 20;

bool make_address(const std::filesystem::path& path, sockaddr_un& a) {
  const std::string& p = path.native();
  if (p.empty() || p.size() >= sizeof(a.sun_path)) {
    return false;
  }
  std::memset(&a, 0, sizeof(a));
  a.sun_family = AF_UNIX;
  std::memcpy(a.sun_path, p.data(), p.size());
  return true;
}

void set_timeouts(int fd, std::chrono::milliseconds t) {
  timeval tv{};
  tv.tv_sec = static_cast<time_t>(t.count() / 1000);
  tv.tv_usec = static_cast<suseconds_t>((t.count() % 1000) * 1000);
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// Reads up to the first newline. nullopt on timeout, error, or end of stream without one.
std::optional<std::string> read_line(int fd, std::size_t max = max_line) {
  std::string line;
  char c = 0;
  while (line.size() < max) {
    const ssize_t n = ::recv(fd, &c, 1, 0);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return std::nullopt;
    }
    if (c == '\n') {
      return line;
    }
    line += c;
  }
  return std::nullopt;
}

bool write_all(int fd, std::string_view s) {
  while (!s.empty()) {
    const ssize_t n = ::send(fd, s.data(), s.size(), MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return false;
    }
    s.remove_prefix(static_cast<std::size_t>(n));
  }
  return true;
}

bool peer_allowed(int fd) {
#ifdef SO_PEERCRED
  ucred cred{};
  socklen_t len = sizeof(cred);
  if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
    return false;
  }
  return cred.uid == 0 || cred.uid == ::geteuid();
#else
  uid_t uid = 0;
  gid_t gid = 0;
  if (::getpeereid(fd, &uid, &gid) != 0) {
    return false;
  }
  return uid == 0 || uid == ::geteuid();
#endif
}

}

struct ControlServer::Impl {
  std::filesystem::path path;
  Handler handler;
  int listen_fd = -1;
  int stop_read = -1;
  int stop_write = -1;
  ino_t inode = 0;
  std::thread thread;

  void serve(int fd) {
    set_timeouts(fd, std::chrono::seconds(2));
    if (!peer_allowed(fd)) {
      write_all(fd, "error not allowed\n");
      return;
    }
    auto request = read_line(fd);
    if (!request) {
      return;
    }
    write_all(fd, handler(*request) + "\n");
  }

  void run() {
    for (;;) {
      pollfd fds[2] = {{listen_fd, POLLIN, 0}, {stop_read, POLLIN, 0}};
      if (::poll(fds, 2, -1) < 0) {
        if (errno == EINTR) {
          continue;
        }
        return;
      }
      if (fds[1].revents != 0) {
        return;
      }
      if ((fds[0].revents & POLLIN) == 0) {
        continue;
      }
      const int fd = ::accept(listen_fd, nullptr, nullptr);
      if (fd < 0) {
        continue;
      }
      ::fcntl(fd, F_SETFD, FD_CLOEXEC);
      serve(fd);
      ::close(fd);
    }
  }

  ~Impl() {
    if (thread.joinable()) {
      const char b = 0;
      (void)!::write(stop_write, &b, 1);
      thread.join();
    }
    for (int fd : {listen_fd, stop_read, stop_write}) {
      if (fd >= 0) {
        ::close(fd);
      }
    }
    // Leave the file alone if someone else has put a socket there since.
    struct stat st{};
    if (inode != 0 && ::lstat(path.c_str(), &st) == 0 && st.st_ino == inode) {
      ::unlink(path.c_str());
    }
  }
};

ControlServer::ControlServer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

ControlServer::~ControlServer() = default;

std::expected<std::unique_ptr<ControlServer>, std::string> ControlServer::start(const std::filesystem::path& path,
                                                                                Handler handler) {
  sockaddr_un addr{};
  if (!make_address(path, addr)) {
    return std::unexpected("path is empty or too long for a socket");
  }
  struct stat st{};
  if (::lstat(path.c_str(), &st) == 0) {
    if (!S_ISSOCK(st.st_mode)) {
      return std::unexpected("exists and is not a socket");
    }
    if (ask_server(path, "ping", std::chrono::milliseconds(500)).kind == ControlReply::Kind::replied) {
      return std::unexpected("another server answers on it");
    }
    ::unlink(path.c_str());
  }
  auto impl = std::make_unique<Impl>();
  impl->path = path;
  impl->handler = std::move(handler);
  impl->listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (impl->listen_fd < 0) {
    return std::unexpected(std::strerror(errno));
  }
  ::fcntl(impl->listen_fd, F_SETFD, FD_CLOEXEC);
  // Nobody but the owner may connect while the mode is set below.
  const mode_t old_mask = ::umask(0177);
  const int bound = ::bind(impl->listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  const int bind_errno = errno;
  ::umask(old_mask);
  if (bound != 0) {
    return std::unexpected(std::strerror(bind_errno));
  }
  if (::lstat(path.c_str(), &st) == 0) {
    impl->inode = st.st_ino;
  }
  ::chmod(path.c_str(), 0600);
  if (::listen(impl->listen_fd, 8) != 0) {
    return std::unexpected(std::strerror(errno));
  }
  int p[2];
  if (::pipe(p) != 0) {
    return std::unexpected(std::strerror(errno));
  }
  impl->stop_read = p[0];
  impl->stop_write = p[1];
  ::fcntl(p[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(p[1], F_SETFD, FD_CLOEXEC);
  Impl* raw = impl.get();
  impl->thread = std::thread([raw] { raw->run(); });
  return std::unique_ptr<ControlServer>(new ControlServer(std::move(impl)));
}

ControlReply ask_server(const std::filesystem::path& path, std::string_view request,
                        std::chrono::milliseconds timeout) {
  sockaddr_un addr{};
  if (!make_address(path, addr)) {
    return {ControlReply::Kind::failed, "the control path is empty or too long"};
  }
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    return {ControlReply::Kind::failed, std::strerror(errno)};
  }
  ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  set_timeouts(fd, timeout);
  ControlReply out;
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    const int e = errno;
    if (e == ENOENT || e == ECONNREFUSED) {
      out.kind = ControlReply::Kind::not_running;
    } else if (e == EACCES || e == EPERM) {
      out.kind = ControlReply::Kind::denied;
    } else {
      out = {ControlReply::Kind::failed, std::strerror(e)};
    }
  } else if (!write_all(fd, std::string(request) + "\n")) {
    out.kind = ControlReply::Kind::no_answer;
  } else if (auto line = read_line(fd, max_reply)) {
    out = {ControlReply::Kind::replied, std::move(*line)};
  } else {
    out.kind = ControlReply::Kind::no_answer;
  }
  ::close(fd);
  return out;
}

Applied apply_change(const std::filesystem::path& control, std::string_view what) {
  using roommate::admin::ApplyState;
  const std::string by_hand = "run 'systemctl reload roommated' to apply it";
  if (control.empty()) {
    return {true, by_hand, ApplyState::by_hand};
  }
  const auto r = ask_server(control, "reload " + std::string(what));
  switch (r.kind) {
    case ControlReply::Kind::replied: {
      if (r.line == "ok" || r.line.starts_with("ok ")) {
        const auto at = r.line.find("closed=");
        const long closed = at == std::string::npos ? 0 : std::strtol(r.line.c_str() + at + 7, nullptr, 10);
        if (closed <= 0) {
          return {true, "applied", ApplyState::applied};
        }
        return {true, "applied, " + std::to_string(closed) + (closed == 1 ? " session" : " sessions") + " closed",
                ApplyState::applied, closed};
      }
      const std::string why = r.line.starts_with("error ") ? r.line.substr(6) : r.line;
      if (why == "not allowed") {
        return {false, "this account may not ask the server to apply it; " + by_hand, ApplyState::refused};
      }
      return {false, "the server could not apply it: " + why, ApplyState::refused};
    }
    case ControlReply::Kind::not_running:
      return {true, "the server is not running and will use it when it starts", ApplyState::not_running};
    case ControlReply::Kind::denied:
      return {false, control.string() + " is not open to this account; " + by_hand, ApplyState::refused};
    case ControlReply::Kind::no_answer:
      return {false, "the server did not answer; " + by_hand, ApplyState::unreachable};
    case ControlReply::Kind::failed:
      break;
  }
  return {false, "the server cannot be reached (" + r.line + "); " + by_hand, ApplyState::unreachable};
}

}
