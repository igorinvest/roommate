#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/base/net.hpp"

namespace roommate::app {

struct TlsVerify {
  // Empty: the system's trusted certificates.
  std::filesystem::path ca_file;
};

// A blocking client connection with a timeout on every send and receive, for short checks and
// downloads in the command-line tools. Optionally TLS on top. Closes the socket when destroyed.
class Connection {
public:
  static Connection to_host(const std::string& host, std::uint16_t port, std::chrono::seconds timeout,
                            std::string& error);
  static Connection to(core::Endpoint at, std::chrono::seconds timeout, std::string& error);
  static Connection to_unix(const std::string& path, std::chrono::seconds timeout, std::string& error);

  Connection(Connection&&) noexcept;
  Connection& operator=(Connection&&) noexcept;
  ~Connection();

  bool open() const noexcept { return fd_ >= 0; }

  // Without `verify` any certificate is accepted: for checks where only the answer matters.
  bool start_tls(const std::string& server_name, const TlsVerify* verify, std::string& error);
  bool send(std::string_view data);
  // Up to `max` bytes of whatever arrives first; empty when the peer closed or the timeout passed.
  std::string read_some(std::size_t max);
  // Reads until the peer closes. False when more than `max` bytes arrive.
  bool read_all(std::string& out, std::size_t max);

private:
  explicit Connection(int fd);
  struct Tls;

  int fd_ = -1;
  std::unique_ptr<Tls> tls_;
};

// The first line of an HTTP response, without the line end.
std::string status_line(std::string_view response);

}
