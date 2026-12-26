#include "server/fronts/shared_port.hpp"

#include <algorithm>
#include <cerrno>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "core/io/poll.hpp"
#include "core/reality/hello.hpp"
#include "server/fronts/listener_options.hpp"
#include "server/server_core.hpp"

namespace roommate::server {

namespace {

constexpr std::chrono::seconds hello_timeout{10};
constexpr std::size_t look_limit = core::hello::max_hello + 4096;

// The socket counts as readable once it holds this many bytes, or has ended.
void wake_at(int fd, std::size_t bytes) {
  const int n = static_cast<int>(bytes);
  (void)::setsockopt(fd, SOL_SOCKET, SO_RCVLOWAT, &n, sizeof n);
}

}

struct SharedPort::Waiting {
  explicit Waiting(core::Loop& loop) : timer(loop) {}
  std::unique_ptr<core::Poll> poll;
  core::Timer timer;
  std::size_t seen = 0;
};

SharedPort::SharedPort(ServerCore& server, Take http2, Take other)
    : server_(server), http2_(std::move(http2)), other_(std::move(other)) {}

SharedPort::~SharedPort() { close(); }

core::Status SharedPort::listen(const core::Endpoint& at, const std::string& congestion) {
  auto bound = core::TcpListener::bind(server_.loop(), core::Address::from(at));
  if (!bound) {
    return core::fail(core::Errc::socket);
  }
  listener_ = std::move(*bound);
  set_listener_options(server_, listener_->fd(), congestion);
  if (!listener_->listen(512, [this] { on_accept(); })) {
    listener_.reset();
    return core::fail(core::Errc::socket);
  }
  return {};
}

void SharedPort::close() {
  listener_.reset();
  while (!waiting_.empty()) {
    drop(waiting_.begin()->first);
  }
}

void SharedPort::on_accept() {
  const auto accepted = listener_->accept_socket(server_.loop());
  if (!accepted) {
    return;
  }
  const int fd = *accepted;
  auto w = std::make_unique<Waiting>(server_.loop());
  auto poll = core::Poll::readable(server_.loop(), fd, [this, fd](int status) {
    if (status < 0) {
      drop(fd);
    } else {
      look(fd);
    }
  });
  if (!poll) {
    ::close(fd);
    return;
  }
  w->poll = std::move(*poll);
  w->timer.start(hello_timeout, [this, fd] { drop(fd); });
  waiting_[fd] = std::move(w);
}

void SharedPort::look(int fd) {
  const auto it = waiting_.find(fd);
  if (it == waiting_.end()) {
    return;
  }
  std::vector<std::uint8_t> bytes(look_limit);
  const auto n = ::recv(fd, bytes.data(), bytes.size(), MSG_PEEK | MSG_DONTWAIT);
  if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
    return;
  }
  // Nothing new although the socket is readable: the visitor has stopped sending in the middle.
  if (n <= 0 || static_cast<std::size_t>(n) == it->second->seen) {
    drop(fd);
    return;
  }
  const auto size = static_cast<std::size_t>(n);
  const auto first = core::hello::parse(std::span(bytes).first(size));
  if (first.status == core::hello::Status::need_more && size < bytes.size()) {
    it->second->seen = size;
    wake_at(fd, size + 1);
    return;
  }
  wake_at(fd, 1);
  waiting_.erase(it);
  const auto& offers = first.hello.alpn;
  const bool http2 =
      first.status == core::hello::Status::ok && std::find(offers.begin(), offers.end(), "h2") != offers.end();
  (http2 ? http2_ : other_)(fd);
}

void SharedPort::drop(int fd) {
  waiting_.erase(fd);
  ::close(fd);
}

}
