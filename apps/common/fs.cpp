#include "fs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <iterator>

namespace roommate::app {

std::optional<std::string> read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) {
    return std::nullopt;
  }
  return data;
}

bool write_file_atomic(const std::filesystem::path& path, const std::string& content, mode_t mode, uid_t uid,
                       gid_t gid) {
  const auto tmp = path.string() + ".new";
  ::unlink(tmp.c_str());
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    return false;
  }
  std::size_t off = 0;
  while (off < content.size()) {
    const auto n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) {
      ::close(fd);
      ::unlink(tmp.c_str());
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  if (::fsync(fd) != 0 || ::close(fd) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  if (::chmod(tmp.c_str(), mode) != 0 || (::geteuid() == 0 && ::chown(tmp.c_str(), uid, gid) != 0)) {
    ::unlink(tmp.c_str());
    return false;
  }
  if (::rename(tmp.c_str(), path.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

bool write_file_like(const std::filesystem::path& path, const std::string& content, mode_t new_mode) {
  struct stat st {};
  if (::stat(path.c_str(), &st) == 0) {
    return write_file_atomic(path, content, st.st_mode & 07777, st.st_uid, st.st_gid);
  }
  return write_file_atomic(path, content, new_mode, ::geteuid(), ::getegid());
}

}
