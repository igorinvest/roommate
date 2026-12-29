#include "fs.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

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

#ifdef _WIN32

bool write_private_file(const std::filesystem::path& path, const std::string& content) {
  auto temporary = path;
  temporary += L".new";
  const HANDLE file =
      ::CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  const bool ok = ::WriteFile(file, content.data(), static_cast<DWORD>(content.size()), &written, nullptr) &&
                  written == content.size() && ::FlushFileBuffers(file);
  ::CloseHandle(file);
  if (ok && ::MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return true;
  }
  ::DeleteFileW(temporary.c_str());
  return false;
}

#else

bool write_private_file(const std::filesystem::path& path, const std::string& content) {
  return write_file_atomic(path, content, 0600, ::geteuid(), ::getegid());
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
  struct stat st{};
  if (::stat(path.c_str(), &st) == 0) {
    return write_file_atomic(path, content, st.st_mode & 07777, st.st_uid, st.st_gid);
  }
  return write_file_atomic(path, content, new_mode, ::geteuid(), ::getegid());
}

#endif

}
