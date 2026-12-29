#include "control_socket.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace roommate::service {

namespace {

constexpr std::size_t max_connections = 64;
constexpr std::size_t max_connections_of_one_user = 16;
// A program that does not read what it asked for is cut off.
constexpr std::size_t max_waiting = std::size_t{16} << 20;

void close_pipe(uv_pipe_t* pipe) {
  uv_close(reinterpret_cast<uv_handle_t*>(pipe), [](uv_handle_t* h) { delete reinterpret_cast<uv_pipe_t*>(h); });
}

}

class ControlSocket::Connection : public std::enable_shared_from_this<ControlSocket::Connection> {
public:
  Connection(ControlSocket& owner, uv_pipe_t* pipe, const Peer& peer) : owner_(owner), pipe_(pipe), peer_(peer) {
    pipe_->data = this;
  }
  ~Connection() { close(); }
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  const std::string& user() const { return peer_.user; }
  bool watching() const { return watching_; }

  void read() {
    uv_read_start(
        reinterpret_cast<uv_stream_t*>(pipe_),
        [](uv_handle_t* h, std::size_t, uv_buf_t* buf) {
          auto& chunk = static_cast<Connection*>(h->data)->chunk_;
          *buf = uv_buf_init(chunk.data(), static_cast<unsigned>(chunk.size()));
        },
        [](uv_stream_t* s, ssize_t n, const uv_buf_t* buf) {
          const auto self = static_cast<Connection*>(s->data)->shared_from_this();
          if (n < 0) {
            self->end();
          } else {
            self->input_.append(buf->base, static_cast<std::size_t>(n));
            self->next();
          }
        });
  }

  void write(const std::string& line) {
    if (pipe_ == nullptr) {
      return;
    }
    if (uv_stream_get_write_queue_size(reinterpret_cast<uv_stream_t*>(pipe_)) > max_waiting) {
      return end();
    }
    struct Write {
      uv_write_t request{};
      std::string text;
    };
    auto w = std::make_unique<Write>();
    w->text = line + '\n';
    w->request.data = w.get();
    const uv_buf_t buf = uv_buf_init(w->text.data(), static_cast<unsigned>(w->text.size()));
    if (uv_write(&w->request, reinterpret_cast<uv_stream_t*>(pipe_), &buf, 1,
                 [](uv_write_t* r, int) { delete static_cast<Write*>(r->data); }) == 0) {
      (void)w.release();
    } else {
      end();
    }
  }

private:
  // Takes the requests in order: the next one waits until this one is answered.
  void next() {
    while (pipe_ != nullptr && !check_) {
      const auto line_end = input_.find('\n');
      if (line_end == std::string::npos) {
        if (input_.size() > max_request) {
          end();
        }
        return;
      }
      const auto request = parse_request(std::string_view(input_).substr(0, line_end));
      input_.erase(0, line_end + 1);
      if (request) {
        ask_permission(*request);
      } else {
        write(error_reply(request.error().id, request.error().problem));
      }
    }
  }

  void ask_permission(const Request& request) {
    uv_read_stop(reinterpret_cast<uv_stream_t*>(pipe_));
    const auto right = needs_administrator(request.command) ? Right::administer : Right::use;
    const auto tell = [this](const std::string& line) { write(line); };
    check_ = PermissionCheck::start(owner_.loop_, peer_, right, tell, [this, request, right](bool allowed) {
      const auto self = shared_from_this();
      // The answer is part of the check: what follows may not use what the answer holds.
      permitted(Request(request), right, allowed);
    });
  }

  void permitted(Request request, Right right, bool allowed) {
    check_.reset();
    if (request.command == Command::confirm) {
      const bool known = allowed && PermissionCheck::confirm(peer_, request.ticket);
      write(known ? ok_reply(request.id) : error_reply(request.id, "There is nothing to confirm."));
    } else if (allowed) {
      watching_ = watching_ || request.command == Command::watch;
      for (const auto& line : owner_.handler_.answer(request)) {
        write(line);
      }
    } else {
      write(error_reply(request.id, refusal(right)));
    }
    if (pipe_ != nullptr) {
      read();
      next();
    }
  }

  void end() {
    close();
    owner_.drop(this);
  }

  void close() {
    check_.reset();
    if (pipe_ != nullptr) {
      close_pipe(std::exchange(pipe_, nullptr));
    }
  }

  ControlSocket& owner_;
  uv_pipe_t* pipe_;
  Peer peer_;
  bool watching_ = false;
  std::array<char, 16384> chunk_{};
  std::string input_;
  std::unique_ptr<PermissionCheck> check_;
};

std::expected<std::unique_ptr<ControlSocket>, std::string> ControlSocket::open(core::Loop& loop,
                                                                               const std::filesystem::path& path,
                                                                               Handler handler) {
#ifndef _WIN32  // where it is no file
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::filesystem::remove(path, ec);
#endif
  std::unique_ptr<ControlSocket> out(new ControlSocket(loop, std::move(handler)));
  out->listener_ = new uv_pipe_t{};
  uv_pipe_init(loop.native(), out->listener_, 0);
  out->listener_->data = out.get();
  int failed = uv_pipe_bind(out->listener_, path.string().c_str());
  if (failed == 0 && !open_to_users(*out->listener_)) {
    failed = UV_EPERM;
  }
  if (failed == 0) {
    failed = uv_listen(reinterpret_cast<uv_stream_t*>(out->listener_), 16, [](uv_stream_t* s, int status) {
      if (status == 0) {
        static_cast<ControlSocket*>(s->data)->accept();
      }
    });
  }
  if (failed != 0) {
    return std::unexpected(uv_strerror(failed));
  }
  return out;
}

ControlSocket::~ControlSocket() {
  connections_.clear();
  if (listener_ != nullptr) {
    close_pipe(listener_);
  }
}

void ControlSocket::accept() {
  auto* pipe = new uv_pipe_t{};
  uv_pipe_init(loop_.native(), pipe, 0);
  if (uv_accept(reinterpret_cast<uv_stream_t*>(listener_), reinterpret_cast<uv_stream_t*>(pipe)) != 0) {
    return close_pipe(pipe);
  }
  const auto peer = Peer::of(*pipe);
  if (!peer || connections_.size() >= max_connections || connections_of(peer->user) >= max_connections_of_one_user) {
    return close_pipe(pipe);
  }
  connections_.push_back(std::make_shared<Connection>(*this, pipe, *peer));
  connections_.back()->read();
}

void ControlSocket::drop(Connection* c) {
  loop_.post([this, alive = lifetime_.watch(), gone = c->weak_from_this()] {
    if (alive) {
      std::erase_if(connections_, [&gone](const auto& known) { return known == gone.lock(); });
    }
  });
}

std::size_t ControlSocket::connections_of(const std::string& user) const {
  return static_cast<std::size_t>(
      std::count_if(connections_.begin(), connections_.end(), [&user](const auto& c) { return c->user() == user; }));
}

void ControlSocket::tell_watchers(const std::string& line) {
  for (const auto& c : connections_) {
    if (c->watching()) {
      c->write(line);
    }
  }
}

}
