#include "core/io/tcp.hpp"

#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#endif

namespace roommate::core {

struct TcpStream::State {
  uv_tcp_t handle{};
  bool open = true;
  bool reading = false;
  Reader reader;
  std::span<char> buffer;
  Done connected;
};

namespace {

using StreamState = TcpStream::State;

struct ConnectReq {
  uv_connect_t req{};
  StreamState* state = nullptr;
};

struct WriteReq {
  uv_write_t req{};
  StreamState* state = nullptr;
  std::vector<std::uint8_t> data;
  TcpStream::Done done;
};

struct ShutdownReq {
  uv_shutdown_t req{};
  StreamState* state = nullptr;
  TcpStream::Done done;
};

uv_stream_t* stream_of(StreamState* s) { return reinterpret_cast<uv_stream_t*>(&s->handle); }

// Windows has two types for this, a handle and a number.
Socket socket_of(uv_os_fd_t fd) { return (Socket)fd; }

void close_state(StreamState* s) {
  s->open = false;
  s->reader = {};
  s->connected = nullptr;
  if (s->reading) {
    uv_read_stop(stream_of(s));
    s->reading = false;
  }
  uv_close(reinterpret_cast<uv_handle_t*>(&s->handle),
           [](uv_handle_t* h) { delete static_cast<StreamState*>(h->data); });
}

void start_reading(StreamState* s) {
  if (!s->open || s->reading || !s->reader.data) {
    return;
  }
  s->reading = true;
  uv_read_start(
      stream_of(s),
      [](uv_handle_t* h, std::size_t, uv_buf_t* buf) {
        auto* st = static_cast<StreamState*>(h->data);
        buf->base = st->buffer.data();
        buf->len = static_cast<decltype(buf->len)>(st->buffer.size());
      },
      [](uv_stream_t* h, ssize_t n, const uv_buf_t* buf) {
        auto* st = static_cast<StreamState*>(h->data);
        if (!st->open || n == 0) {
          return;
        }
        if (n < 0) {
          uv_read_stop(h);
          st->reading = false;
          if (st->reader.end) {
            auto end = st->reader.end;
            end(static_cast<int>(n));
          }
          return;
        }
        auto data = st->reader.data;
        data(std::span(reinterpret_cast<const std::uint8_t*>(buf->base), static_cast<std::size_t>(n)));
      });
}

}

Result<std::unique_ptr<TcpStream>> TcpStream::connect(Loop& loop, const Address& to, Done connected,
                                                      PrepareFn prepare) {
  std::unique_ptr<TcpStream> s(new TcpStream());
  auto* st = new State();
  st->handle.data = st;
  if (uv_tcp_init(loop.native(), &st->handle) != 0) {
    delete st;
    return fail(Errc::socket);
  }
  s->state_ = st;
  if (prepare) {
    const auto fd = open_socket(to.get()->sa_family, SOCK_STREAM);
    if (fd == no_socket) {
      return fail(Errc::socket);
    }
    prepare(fd);
    if (uv_tcp_open(&st->handle, fd) != 0) {
      close_socket(fd);
      return fail(Errc::socket);
    }
  }
  uv_tcp_nodelay(&st->handle, 1);
  st->connected = std::move(connected);
  auto* req = new ConnectReq();
  req->req.data = req;
  req->state = st;
  if (uv_tcp_connect(&req->req, &st->handle, to.get(), [](uv_connect_t* r, int status) {
        std::unique_ptr<ConnectReq> req(static_cast<ConnectReq*>(r->data));
        auto* st = req->state;
        if (!st->open || !st->connected) {
          return;
        }
        auto done = std::move(st->connected);
        st->connected = nullptr;
        done(status);
      }) != 0) {
    delete req;
    return fail(Errc::socket);
  }
  return s;
}

TcpStream::~TcpStream() { close(); }

void TcpStream::read(Reader reader, std::span<char> buffer) {
  if (state_ == nullptr || !state_->open) {
    return;
  }
  state_->reader = std::move(reader);
  state_->buffer = buffer;
  start_reading(state_);
}

void TcpStream::pause() {
  if (state_ != nullptr && state_->open && state_->reading) {
    uv_read_stop(stream_of(state_));
    state_->reading = false;
  }
}

void TcpStream::resume() {
  if (state_ != nullptr) {
    start_reading(state_);
  }
}

bool TcpStream::paused() const noexcept { return state_ == nullptr || !state_->reading; }

bool TcpStream::write(std::span<const std::uint8_t> data, Done done) {
  if (state_ == nullptr || !state_->open) {
    return false;
  }
  auto* w = new WriteReq();
  w->req.data = w;
  w->state = state_;
  w->data.assign(data.begin(), data.end());
  w->done = std::move(done);
  uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data.data()), static_cast<unsigned>(w->data.size()));
  if (uv_write(&w->req, stream_of(state_), &b, 1, [](uv_write_t* r, int status) {
        std::unique_ptr<WriteReq> w(static_cast<WriteReq*>(r->data));
        if (w->state->open && w->done) {
          w->done(status);
        }
      }) != 0) {
    delete w;
    return false;
  }
  return true;
}

bool TcpStream::shutdown(Done done) {
  if (state_ == nullptr || !state_->open) {
    return false;
  }
  auto* req = new ShutdownReq();
  req->req.data = req;
  req->state = state_;
  req->done = std::move(done);
  if (uv_shutdown(&req->req, stream_of(state_), [](uv_shutdown_t* r, int status) {
        std::unique_ptr<ShutdownReq> req(static_cast<ShutdownReq*>(r->data));
        if (req->state->open && req->done) {
          req->done(status);
        }
      }) != 0) {
    delete req;
    return false;
  }
  return true;
}

void TcpStream::close() {
  if (state_ == nullptr) {
    return;
  }
  close_state(state_);
  state_ = nullptr;
}

bool TcpStream::closed() const noexcept { return state_ == nullptr; }

std::size_t TcpStream::queued() const noexcept {
  return state_ == nullptr ? 0 : uv_stream_get_write_queue_size(reinterpret_cast<const uv_stream_t*>(&state_->handle));
}

Socket TcpStream::fd() const noexcept {
  uv_os_fd_t fd{};
  if (state_ == nullptr || uv_fileno(reinterpret_cast<const uv_handle_t*>(&state_->handle), &fd) != 0) {
    return no_socket;
  }
  return socket_of(fd);
}

struct TcpListener::State {
  uv_tcp_t handle{};
  Accept on_connection;
};

Result<std::unique_ptr<TcpListener>> TcpListener::bind(Loop& loop, const Address& local) {
  std::unique_ptr<TcpListener> l(new TcpListener());
  auto* st = new State();
  st->handle.data = st;
  if (uv_tcp_init(loop.native(), &st->handle) != 0) {
    delete st;
    return fail(Errc::socket);
  }
  l->state_ = st;
  if (uv_tcp_bind(&st->handle, local.get(), 0) != 0) {
    return fail(Errc::socket);
  }
  return l;
}

TcpListener::~TcpListener() { close(); }

Status TcpListener::listen(int backlog, Accept on_connection) {
  if (state_ == nullptr) {
    return fail(Errc::socket);
  }
  state_->on_connection = std::move(on_connection);
  if (uv_listen(reinterpret_cast<uv_stream_t*>(&state_->handle), backlog, [](uv_stream_t* s, int status) {
        auto* st = static_cast<State*>(s->data);
        if (status == 0 && st->on_connection) {
          auto cb = st->on_connection;
          cb();
        }
      }) != 0) {
    return fail(Errc::socket);
  }
  return {};
}

void TcpListener::close() {
  if (state_ == nullptr) {
    return;
  }
  state_->on_connection = nullptr;
  uv_close(reinterpret_cast<uv_handle_t*>(&state_->handle),
           [](uv_handle_t* h) { delete static_cast<State*>(h->data); });
  state_ = nullptr;
}

Socket TcpListener::fd() const noexcept {
  uv_os_fd_t fd{};
  if (state_ == nullptr || uv_fileno(reinterpret_cast<const uv_handle_t*>(&state_->handle), &fd) != 0) {
    return no_socket;
  }
  return socket_of(fd);
}

Result<std::unique_ptr<TcpStream>> TcpStream::accept(Loop& loop, TcpListener& listener) {
  if (listener.state_ == nullptr) {
    return fail(Errc::socket);
  }
  std::unique_ptr<TcpStream> s(new TcpStream());
  auto* st = new State();
  st->handle.data = st;
  if (uv_tcp_init(loop.native(), &st->handle) != 0) {
    delete st;
    return fail(Errc::socket);
  }
  s->state_ = st;
  if (uv_accept(reinterpret_cast<uv_stream_t*>(&listener.state_->handle), stream_of(st)) != 0) {
    return fail(Errc::socket);
  }
  uv_tcp_nodelay(&st->handle, 1);
  return s;
}

Result<std::unique_ptr<TcpStream>> TcpStream::adopt(Loop& loop, Socket fd) {
  std::unique_ptr<TcpStream> s(new TcpStream());
  auto* st = new State();
  st->handle.data = st;
  if (uv_tcp_init(loop.native(), &st->handle) != 0) {
    delete st;
    close_socket(fd);
    return fail(Errc::socket);
  }
  s->state_ = st;
  if (uv_tcp_open(&st->handle, fd) != 0) {
    close_socket(fd);
    return fail(Errc::socket);
  }
  uv_tcp_nodelay(&st->handle, 1);
  return s;
}

#ifndef _WIN32
Result<Socket> TcpListener::accept_socket(Loop& loop) {
  auto stream = TcpStream::accept(loop, *this);
  if (!stream) {
    return fail(stream.error());
  }
  // The stream closes its own descriptor when it goes; the connection stays open through this one.
  const int fd = ::fcntl((*stream)->fd(), F_DUPFD_CLOEXEC, 0);
  return fd < 0 ? Result<Socket>(fail(Errc::socket)) : Result<Socket>(fd);
}
#endif

}
