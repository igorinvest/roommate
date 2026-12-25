#include "net_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "core/base/pin.hpp"

namespace roommate::app {

struct Connection::Tls {
  bssl::UniquePtr<SSL_CTX> ctx;
  bssl::UniquePtr<SSL> ssl;
};

namespace {

int connect_fd(const sockaddr* addr, socklen_t len, std::chrono::seconds timeout) {
  const int fd = ::socket(addr->sa_family, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  timeval tv{static_cast<decltype(tv.tv_sec)>(timeout.count()), 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#if defined(SO_NOSIGPIPE)
  const int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  if (::connect(fd, addr, len) != 0) {
    const int e = errno;
    ::close(fd);
    errno = e;
    return -1;
  }
  return fd;
}

#if defined(MSG_NOSIGNAL)
constexpr int send_flags = MSG_NOSIGNAL;
#else
constexpr int send_flags = 0;
#endif

}

Connection::Connection(int fd) : fd_(fd) {}

Connection::Connection(Connection&& o) noexcept : fd_(o.fd_), tls_(std::move(o.tls_)) { o.fd_ = -1; }

Connection& Connection::operator=(Connection&& o) noexcept {
  if (this != &o) {
    tls_.reset();
    if (fd_ >= 0) {
      ::close(fd_);
    }
    fd_ = o.fd_;
    tls_ = std::move(o.tls_);
    o.fd_ = -1;
  }
  return *this;
}

Connection::~Connection() {
  tls_.reset();
  if (fd_ >= 0) {
    ::close(fd_);
  }
}

Connection Connection::to_host(const std::string& host, std::uint16_t port, std::chrono::seconds timeout,
                               std::string& error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const auto service = std::to_string(port);
  if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &res) != 0) {
    error = "cannot resolve " + host;
    return Connection(-1);
  }
  int fd = -1;
  for (auto* a = res; a != nullptr && fd < 0; a = a->ai_next) {
    fd = connect_fd(a->ai_addr, a->ai_addrlen, timeout);
  }
  ::freeaddrinfo(res);
  if (fd < 0) {
    error = "cannot connect to " + host + ":" + service;
  }
  return Connection(fd);
}

Connection Connection::to(core::Endpoint at, std::chrono::seconds timeout, std::string& error) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(at.port);
  addr.sin_addr.s_addr = htonl(at.addr.value);
  const int fd = connect_fd(reinterpret_cast<sockaddr*>(&addr), sizeof(addr), timeout);
  if (fd < 0) {
    error = "cannot connect to " + at.str() + ": " + std::strerror(errno);
  }
  return Connection(fd);
}

Connection Connection::to_unix(const std::string& path, std::chrono::seconds timeout, std::string& error) {
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (path.size() >= sizeof(addr.sun_path)) {
    error = "socket path too long";
    return Connection(-1);
  }
  std::memcpy(addr.sun_path, path.c_str(), path.size());
  const int fd = connect_fd(reinterpret_cast<sockaddr*>(&addr), sizeof(addr), timeout);
  if (fd < 0) {
    error = std::string("cannot connect: ") + std::strerror(errno);
  }
  return Connection(fd);
}

bool Connection::start_tls(const std::string& server_name, const TlsVerify* verify, std::string& error) {
  auto t = std::make_unique<Tls>();
  t->ctx.reset(SSL_CTX_new(TLS_method()));
  SSL_CTX_set_min_proto_version(t->ctx.get(), TLS1_2_VERSION);
  if (verify != nullptr) {
    SSL_CTX_set_verify(t->ctx.get(), SSL_VERIFY_PEER, nullptr);
    if (verify->ca_file.empty() ? SSL_CTX_set_default_verify_paths(t->ctx.get()) != 1
                                : SSL_CTX_load_verify_locations(t->ctx.get(), verify->ca_file.c_str(), nullptr) != 1) {
      error = "cannot load trusted certificates";
      return false;
    }
  }
  t->ssl.reset(SSL_new(t->ctx.get()));
  SSL_set_fd(t->ssl.get(), fd_);
  if (core::sendable_name(server_name)) {
    SSL_set_tlsext_host_name(t->ssl.get(), server_name.c_str());
  }
  if (verify != nullptr) {
    X509_VERIFY_PARAM_set1_host(SSL_get0_param(t->ssl.get()), server_name.c_str(), server_name.size());
  }
  if (SSL_connect(t->ssl.get()) != 1) {
    error = verify != nullptr ? "TLS handshake with " + server_name + " failed (certificate not trusted?)"
                              : std::string("TLS handshake failed");
    return false;
  }
  tls_ = std::move(t);
  return true;
}

bool Connection::send(std::string_view data) {
  if (fd_ < 0) {
    return false;
  }
  while (!data.empty()) {
    long n = 0;
    if (tls_) {
      n = SSL_write(tls_->ssl.get(), data.data(), static_cast<int>(data.size()));
    } else {
      n = ::send(fd_, data.data(), data.size(), send_flags);
    }
    if (n <= 0) {
      return false;
    }
    data.remove_prefix(static_cast<std::size_t>(n));
  }
  return true;
}

std::string Connection::read_some(std::size_t max) {
  std::string out(max, '\0');
  long n = 0;
  if (fd_ >= 0) {
    n = tls_ ? SSL_read(tls_->ssl.get(), out.data(), static_cast<int>(max)) : ::recv(fd_, out.data(), max, 0);
  }
  out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
  return out;
}

bool Connection::read_all(std::string& out, std::size_t max) {
  for (;;) {
    auto chunk = read_some(16384);
    if (chunk.empty()) {
      return true;
    }
    out += chunk;
    if (out.size() > max) {
      return false;
    }
  }
}

std::string status_line(std::string_view response) {
  const auto end = response.find("\r\n");
  return std::string(end == std::string_view::npos ? response : response.substr(0, end));
}

}
