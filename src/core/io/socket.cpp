#include "core/io/socket.hpp"

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace roommate::core {

#ifdef _WIN32

Socket open_socket(int family, int type) noexcept {
  return ::WSASocketW(family, type, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

void close_socket(Socket s) noexcept { ::closesocket(s); }

#else

Socket open_socket(int family, int type) noexcept {
  const int fd = ::socket(family, type, 0);
  if (fd >= 0) {
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  }
  return fd;
}

void close_socket(Socket s) noexcept { ::close(s); }

#endif

}
