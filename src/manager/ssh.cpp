#include "manager/ssh.hpp"

#include <fcntl.h>
#include <libssh2.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <span>

#include "keys.hpp"

namespace roommate::manager {

namespace {

using Clock = std::chrono::steady_clock;

// How long a server may take to accept a command. A connection that died quietly (sleep, another
// network) shows only here, so this is what the operator waits before it is opened again.
constexpr auto start_timeout = std::chrono::seconds(10);

void init_once() {
  static std::once_flag once;
  std::call_once(once, [] { (void)libssh2_init(0); });
}

int ms_left(Clock::time_point deadline) {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
  return left <= 0 ? 0 : static_cast<int>(std::min<long long>(left, 1000LL * 60 * 60));
}

// A TCP connection to host:port, or why not, within `deadline`.
std::expected<int, std::string> dial(const Target& t, Clock::time_point deadline) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const auto port = std::to_string(t.port);
  if (const int rc = getaddrinfo(t.host.c_str(), port.c_str(), &hints, &found); rc != 0) {
    return std::unexpected(std::string("cannot find ") + t.host + ": " + gai_strerror(rc));
  }
  std::string why = "no address";
  int fd = -1;
  for (addrinfo* a = found; a != nullptr && fd < 0; a = a->ai_next) {
    const int s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s < 0) {
      continue;
    }
    const int flags = fcntl(s, F_GETFL, 0);
    (void)fcntl(s, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(s, a->ai_addr, a->ai_addrlen);
    if (rc != 0 && errno == EINPROGRESS) {
      pollfd p{s, POLLOUT, 0};
      rc = poll(&p, 1, ms_left(deadline));
      if (rc == 1) {
        int err = 0;
        socklen_t len = sizeof err;
        (void)getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
        rc = err == 0 ? 0 : -1;
        errno = err;
      } else {
        rc = -1;
        errno = ETIMEDOUT;
      }
    }
    if (rc == 0) {
      (void)fcntl(s, F_SETFL, flags);
      fd = s;
    } else {
      why = std::strerror(errno);
      close(s);
    }
  }
  freeaddrinfo(found);
  if (fd < 0) {
    return std::unexpected("cannot connect to " + t.host + " port " + std::to_string(t.port) + ": " + why);
  }
  return fd;
}

std::string session_error(LIBSSH2_SESSION* s) {
  char* msg = nullptr;
  int len = 0;
  libssh2_session_last_error(s, &msg, &len, 0);
  return msg != nullptr ? std::string(msg, static_cast<std::size_t>(len)) : std::string("SSH error");
}

int sign_callback(LIBSSH2_SESSION*, unsigned char** sig, std::size_t* sig_len, const unsigned char* data,
                  std::size_t data_len, void** abstract) {
  const auto* creds = static_cast<const Credentials*>(*abstract);
  auto signature = creds->sign(std::string_view(reinterpret_cast<const char*>(data), data_len));
  if (!signature || signature->empty()) {
    return -1;
  }
  // libssh2 frees it with its allocator, which is malloc unless the session was given another.
  *sig = static_cast<unsigned char*>(std::malloc(signature->size()));
  if (*sig == nullptr) {
    return -1;
  }
  std::memcpy(*sig, signature->data(), signature->size());
  *sig_len = signature->size();
  return 0;
}

}

struct SshSession::Impl {
  int fd = -1;
  LIBSSH2_SESSION* s = nullptr;

  ~Impl() {
    if (s != nullptr) {
      libssh2_session_set_blocking(s, 1);
      libssh2_session_set_timeout(s, 2000);
      (void)libssh2_session_disconnect(s, "bye");
      libssh2_session_free(s);
    }
    if (fd >= 0) {
      close(fd);
    }
  }

  // Waits until the socket can go on in the direction libssh2 is blocked on, or the deadline.
  bool wait(Clock::time_point deadline) const {
    const int dir = libssh2_session_block_directions(s);
    pollfd p{fd, 0, 0};
    if ((dir & LIBSSH2_SESSION_BLOCK_INBOUND) != 0) {
      p.events |= POLLIN;
    }
    if ((dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0) {
      p.events |= POLLOUT;
    }
    if (p.events == 0) {
      p.events = POLLIN;
    }
    const int left = ms_left(deadline);
    return left > 0 && poll(&p, 1, std::min(left, 1000)) >= 0;
  }
};

SshSession::SshSession(std::unique_ptr<Impl> impl, std::string fingerprint)
    : impl_(std::move(impl)), fingerprint_(std::move(fingerprint)) {}

SshSession::~SshSession() = default;

std::expected<std::unique_ptr<SshSession>, SshError> SshSession::open(const Target& target, const Credentials& creds,
                                                                const std::string& pinned,
                                                                std::chrono::seconds timeout) {
  init_once();
  const auto deadline = Clock::now() + timeout;
  auto fd = dial(target, deadline);
  if (!fd) {
    return std::unexpected(SshError{SshFail::unreachable, fd.error()});
  }
  auto impl = std::make_unique<Impl>();
  impl->fd = *fd;
  impl->s = libssh2_session_init();
  if (impl->s == nullptr) {
    return std::unexpected(SshError{SshFail::unreachable, "SSH could not start"});
  }
  libssh2_session_set_blocking(impl->s, 1);
  libssh2_session_set_timeout(impl->s, static_cast<long>(ms_left(deadline)));
  if (libssh2_session_handshake(impl->s, impl->fd) != 0) {
    return std::unexpected(SshError{SshFail::unreachable, "the SSH handshake failed: " + session_error(impl->s)});
  }
  const auto* hash = reinterpret_cast<const std::uint8_t*>(libssh2_hostkey_hash(impl->s, LIBSSH2_HOSTKEY_HASH_SHA256));
  if (hash == nullptr) {
    return std::unexpected(SshError{SshFail::unreachable, "the server showed no host key"});
  }
  const auto fingerprint = fingerprint_of_hash(std::span<const std::uint8_t>(hash, 32));
  if (!pinned.empty() && fingerprint != pinned) {
    return std::unexpected(SshError{
        SshFail::host_key_changed,
        "the server's identity changed: expected " + pinned + ", got " + fingerprint +
            ". The server was reinstalled, or someone is between this device and the server."});
  }
  const auto user_len = static_cast<unsigned int>(target.user.size());
  const char* methods = libssh2_userauth_list(impl->s, target.user.c_str(), user_len);
  if (methods == nullptr && libssh2_userauth_authenticated(impl->s) == 0) {
    return std::unexpected(SshError{SshFail::refused, "the server closed the login: " + session_error(impl->s)});
  }
  if (methods != nullptr && std::strstr(methods, "publickey") == nullptr) {
    return std::unexpected(SshError{SshFail::refused, "the server takes no keys for " + target.user +
                                                          ", only: " + methods});
  }
  libssh2_session_set_timeout(impl->s, static_cast<long>(std::max(ms_left(deadline), 1)));
  int rc = 0;
  if (!creds.key_file.empty()) {
    rc = libssh2_userauth_publickey_frommemory(impl->s, target.user.c_str(), target.user.size(), nullptr, 0,
                                               creds.key_file.data(), creds.key_file.size(),
                                               creds.passphrase.empty() ? nullptr : creds.passphrase.c_str());
  } else {
    void* abstract = const_cast<Credentials*>(&creds);
    rc = libssh2_userauth_publickey(impl->s, target.user.c_str(),
                                    reinterpret_cast<const unsigned char*>(creds.public_blob.data()),
                                    creds.public_blob.size(), sign_callback, &abstract);
  }
  if (rc == LIBSSH2_ERROR_FILE) {
    return std::unexpected(SshError{SshFail::bad_key, "the key file could not be read (a wrong passphrase?)"});
  }
  if (rc != 0) {
    if (rc == LIBSSH2_ERROR_TIMEOUT || rc == LIBSSH2_ERROR_SOCKET_DISCONNECT) {
      return std::unexpected(SshError{SshFail::unreachable, session_error(impl->s)});
    }
    return std::unexpected(SshError{SshFail::refused, "the server did not accept the key for " + target.user});
  }
  libssh2_session_set_blocking(impl->s, 0);
  return std::unique_ptr<SshSession>(new SshSession(std::move(impl), fingerprint));
}

std::expected<Output, SshError> SshSession::run(const std::string& command, std::string_view input,
                                             std::chrono::seconds limit) {
  if (dead_) {
    return std::unexpected(SshError{SshFail::closed, "the connection is closed"});
  }
  const auto deadline = Clock::now() + limit;
  auto* s = impl_->s;
  auto fail = [&](const std::string& why) -> std::unexpected<SshError> {
    dead_ = true;
    return std::unexpected(SshError{SshFail::closed, why});
  };

  LIBSSH2_CHANNEL* ch = nullptr;
  const auto start_deadline = std::min(deadline, Clock::now() + start_timeout);
  while ((ch = libssh2_channel_open_session(s)) == nullptr) {
    if (libssh2_session_last_errno(s) != LIBSSH2_ERROR_EAGAIN || !impl_->wait(start_deadline)) {
      dead_ = true;
      return std::unexpected(SshError{SshFail::not_started, "the connection ended: " + session_error(s)});
    }
  }
  struct ChannelGuard {
    LIBSSH2_CHANNEL* ch;
    ~ChannelGuard() { libssh2_channel_free(ch); }
  } guard{ch};

  int rc = 0;
  while ((rc = libssh2_channel_exec(ch, command.c_str())) == LIBSSH2_ERROR_EAGAIN) {
    if (!impl_->wait(deadline)) {
      return fail("the command did not start in time");
    }
  }
  if (rc != 0) {
    return fail("the command could not start: " + session_error(s));
  }

  Output out;
  std::size_t written = 0;
  bool eof_sent = false;
  std::array<char, 32768> buf{};
  for (;;) {
    bool progress = false;
    if (written < input.size()) {
      const auto n = libssh2_channel_write(ch, input.data() + written, input.size() - written);
      if (n > 0) {
        written += static_cast<std::size_t>(n);
        progress = true;
      } else if (n != LIBSSH2_ERROR_EAGAIN) {
        return fail("sending input failed: " + session_error(s));
      }
    }
    if (written == input.size() && !eof_sent) {
      const int e = libssh2_channel_send_eof(ch);
      if (e == 0) {
        eof_sent = true;
        progress = true;
      } else if (e != LIBSSH2_ERROR_EAGAIN) {
        return fail("ending input failed: " + session_error(s));
      }
    }
    const auto n = libssh2_channel_read(ch, buf.data(), buf.size());
    if (n > 0) {
      const std::string_view chunk(buf.data(), static_cast<std::size_t>(n));
      out.out.append(chunk);
      progress = true;
    } else if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) {
      return fail("reading output failed: " + session_error(s));
    }
    const auto m = libssh2_channel_read_stderr(ch, buf.data(), buf.size());
    if (m > 0) {
      out.err.append(buf.data(), static_cast<std::size_t>(m));
      progress = true;
    } else if (m < 0 && m != LIBSSH2_ERROR_EAGAIN) {
      return fail("reading output failed: " + session_error(s));
    }
    if (n == 0 && m <= 0 && libssh2_channel_eof(ch) != 0) {
      break;
    }
    if (!progress) {
      if (Clock::now() >= deadline) {
        return fail("the command took too long (over " + std::to_string(limit.count()) + " s)");
      }
      (void)impl_->wait(deadline);
    }
  }
  while ((rc = libssh2_channel_close(ch)) == LIBSSH2_ERROR_EAGAIN) {
    if (!impl_->wait(deadline)) {
      break;
    }
  }
  while (libssh2_channel_wait_closed(ch) == LIBSSH2_ERROR_EAGAIN) {
    if (!impl_->wait(deadline)) {
      break;
    }
  }
  char* signal = nullptr;
  (void)libssh2_channel_get_exit_signal(ch, &signal, nullptr, nullptr, nullptr, nullptr, nullptr);
  out.code = signal != nullptr ? 128 : libssh2_channel_get_exit_status(ch);
  if (signal != nullptr) {
    libssh2_free(s, signal);
  }
  return out;
}

}
