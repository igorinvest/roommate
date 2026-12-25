#include "core/io/udp.hpp"

#include <array>

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace roommate::core {

struct UdpSocket::State {
  uv_udp_t handle{};
  RecvFn on_recv;
  std::array<char, 65536> buf{};
  bool busy = false;
};

namespace {

void on_alloc(uv_handle_t* h, std::size_t, uv_buf_t* out) {
  auto* st = static_cast<UdpSocket::State*>(h->data);
  if (st->busy) {
    *out = uv_buf_init(nullptr, 0);
    return;
  }
  st->busy = true;
  *out = uv_buf_init(st->buf.data(), static_cast<unsigned int>(st->buf.size()));
}

void on_read(uv_udp_t* h, ssize_t n, const uv_buf_t*, const sockaddr* addr, unsigned) {
  auto* st = static_cast<UdpSocket::State*>(h->data);
  st->busy = false;
  if (n <= 0 || addr == nullptr || !st->on_recv) {
    return;
  }
  const socklen_t len = addr->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
  st->on_recv({reinterpret_cast<const std::uint8_t*>(st->buf.data()), static_cast<std::size_t>(n)},
              core::Address::from(addr, len));
}

// Room for what arrives while this thread is busy.
void set_buffers(uv_udp_t& h) {
  int size = 4 << 20;
  uv_recv_buffer_size(reinterpret_cast<uv_handle_t*>(&h), &size);
  size = 4 << 20;
  uv_send_buffer_size(reinterpret_cast<uv_handle_t*>(&h), &size);
#ifdef __linux__
  // Linux quietly cuts these to a system limit of about 200 KB, unless a program that may set up networks
  // (CAP_NET_ADMIN), as this one, asks this way. Without that right the sizes above stay.
  uv_os_fd_t fd = -1;
  if (uv_fileno(reinterpret_cast<uv_handle_t*>(&h), &fd) == 0) {
    size = 4 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &size, sizeof(size));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUFFORCE, &size, sizeof(size));
  }
#endif
}

}

Result<std::unique_ptr<UdpSocket>> UdpSocket::bind(Loop& loop, const core::Address& local, RecvFn on_recv) {
  std::unique_ptr<UdpSocket> s(new UdpSocket());
  s->state_ = new State();
  s->state_->on_recv = std::move(on_recv);
  s->state_->handle.data = s->state_;
  if (uv_udp_init(loop.native(), &s->state_->handle) != 0) {
    delete s->state_;
    s->state_ = nullptr;
    return fail(Errc::socket);
  }
  if (uv_udp_bind(&s->state_->handle, local.get(), UV_UDP_REUSEADDR) != 0) {
    return fail(Errc::socket);
  }
  if (auto st = s->start(); !st) {
    return fail(st.error());
  }
  return s;
}

Result<std::unique_ptr<UdpSocket>> UdpSocket::connect(Loop& loop, const core::Address& remote, RecvFn on_recv,
                                                      PrepareFn prepare) {
  std::unique_ptr<UdpSocket> s(new UdpSocket());
  s->state_ = new State();
  s->state_->on_recv = std::move(on_recv);
  s->state_->handle.data = s->state_;
  const int family = remote.get()->sa_family;
  int fd = ::socket(family, SOCK_DGRAM, 0);
  if (fd < 0) {
    delete s->state_;
    s->state_ = nullptr;
    return fail(Errc::socket);
  }
  ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  if (prepare) {
    prepare(fd);
  }
  if (uv_udp_init(loop.native(), &s->state_->handle) != 0) {
    ::close(fd);
    delete s->state_;
    s->state_ = nullptr;
    return fail(Errc::socket);
  }
  if (uv_udp_open(&s->state_->handle, fd) != 0) {
    ::close(fd);
    return fail(Errc::socket);
  }
  if (uv_udp_connect(&s->state_->handle, remote.get()) != 0) {
    return fail(Errc::socket);
  }
  s->connected_ = true;
  if (auto st = s->start(); !st) {
    return fail(st.error());
  }
  return s;
}

Status UdpSocket::start() {
  int len = sizeof(local_.storage);
  if (uv_udp_getsockname(&state_->handle, local_.get(), &len) != 0) {
    return fail(Errc::socket);
  }
  local_.len = static_cast<socklen_t>(len);
  set_buffers(state_->handle);
  if (uv_udp_recv_start(&state_->handle, on_alloc, on_read) != 0) {
    return fail(Errc::socket);
  }
  return {};
}

UdpSocket::~UdpSocket() {
  if (state_ == nullptr) {
    return;
  }
  state_->on_recv = nullptr;
  uv_udp_recv_stop(&state_->handle);
  uv_close(reinterpret_cast<uv_handle_t*>(&state_->handle),
           [](uv_handle_t* h) { delete static_cast<State*>(h->data); });
}

bool UdpSocket::send(std::span<const std::uint8_t> data, const core::Address& to) {
  uv_buf_t b = uv_buf_init(const_cast<char*>(reinterpret_cast<const char*>(data.data())),
                           static_cast<unsigned int>(data.size()));
  const int rv = uv_udp_try_send(&state_->handle, &b, 1, connected_ ? nullptr : to.get());
  return rv >= 0;
}

}
