#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

#include "core/base/errc.hpp"
#include "core/io/address.hpp"
#include "core/io/loop.hpp"

namespace roommate::core {

class TcpListener;

class TcpStream {
public:
  using Done = std::function<void(int status)>;
  using PrepareFn = ProtectSocket;

  struct Reader {
    std::function<void(std::span<const std::uint8_t>)> data;
    std::function<void(int status)> end;
  };

  static Result<std::unique_ptr<TcpStream>> connect(Loop& loop, const Address& to, Done connected,
                                                    PrepareFn prepare = nullptr);
  static Result<std::unique_ptr<TcpStream>> accept(Loop& loop, TcpListener& listener);
  // Takes over a connected socket; it is closed even when this fails.
  static Result<std::unique_ptr<TcpStream>> adopt(Loop& loop, Socket fd);
  ~TcpStream();
  TcpStream(const TcpStream&) = delete;
  TcpStream& operator=(const TcpStream&) = delete;

  void read(Reader reader, std::span<char> buffer);
  void pause();
  void resume();
  bool paused() const noexcept;
  bool write(std::span<const std::uint8_t> data, Done done = nullptr);
  bool shutdown(Done done = nullptr);
  void close();
  bool closed() const noexcept;
  std::size_t queued() const noexcept;
  Socket fd() const noexcept;

  struct State;

private:
  TcpStream() = default;
  State* state_ = nullptr;
};

class TcpListener {
public:
  using Accept = std::function<void()>;

  static Result<std::unique_ptr<TcpListener>> bind(Loop& loop, const Address& local);
  ~TcpListener();
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;

  Status listen(int backlog, Accept on_connection);
#ifndef _WIN32
  // The waiting connection as a socket of the caller's, which nothing has read from yet.
  Result<Socket> accept_socket(Loop& loop);
#endif
  void close();
  Socket fd() const noexcept;

  struct State;

private:
  friend class TcpStream;
  TcpListener() = default;
  State* state_ = nullptr;
};

}
