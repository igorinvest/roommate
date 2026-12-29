#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include "authority.hpp"
#include "core/base/lifetime.hpp"
#include "core/io/loop.hpp"
#include "protocol.hpp"

namespace roommate::service {

// What the app talks to: a socket on Linux, a named pipe on Windows. Every program on the computer can open it, so each
// request is checked first: whether it can be understood, and whether that person may ask for it.
class ControlSocket {
public:
  struct Handler {
    // The lines to answer an allowed request with.
    std::function<std::vector<std::string>(const Request&)> answer;
  };

  static std::expected<std::unique_ptr<ControlSocket>, std::string> open(core::Loop& loop,
                                                                         const std::filesystem::path& path,
                                                                         Handler handler);
  ~ControlSocket();
  ControlSocket(const ControlSocket&) = delete;
  ControlSocket& operator=(const ControlSocket&) = delete;

  // To every connection that asked to watch.
  void tell_watchers(const std::string& line);

private:
  class Connection;

  ControlSocket(core::Loop& loop, Handler handler) : loop_(loop), handler_(std::move(handler)) {}
  void accept();
  // Not at once: the connection may be the one that calls.
  void drop(Connection* c);
  std::size_t connections_of(const std::string& user) const;

  core::Loop& loop_;
  Handler handler_;
  uv_pipe_t* listener_ = nullptr;
  std::list<std::shared_ptr<Connection>> connections_;
  core::Lifetime lifetime_;
};

}
