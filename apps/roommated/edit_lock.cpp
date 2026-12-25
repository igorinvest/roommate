#include "edit_lock.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <thread>

namespace roommated {

EditLock& EditLock::operator=(EditLock&& other) noexcept {
  if (this != &other) {
    if (fd_ >= 0) {
      ::close(fd_);
    }
    fd_ = other.fd_;
    other.fd_ = -1;
  }
  return *this;
}

EditLock::~EditLock() {
  if (fd_ >= 0) {
    ::close(fd_);
  }
}

std::filesystem::path lock_path(const std::filesystem::path& file) {
  auto p = file;
  p += ".lock";
  return p;
}

std::expected<EditLock, std::string> lock_edits(const std::filesystem::path& file,
                                                std::chrono::milliseconds wait) {
  const auto path = lock_path(file);
  const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    return std::unexpected("cannot open " + path.string() + ": " + std::strerror(errno));
  }
  const auto deadline = std::chrono::steady_clock::now() + wait;
  for (;;) {
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
      return EditLock(fd);
    }
    if (errno != EWOULDBLOCK && errno != EINTR) {
      const int e = errno;
      ::close(fd);
      return std::unexpected("cannot lock " + path.string() + ": " + std::strerror(e));
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      ::close(fd);
      return std::unexpected("busy: another command is changing this server (" + path.string() +
                             "); try again");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

}
