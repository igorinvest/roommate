#pragma once

// SSH for the server manager: log in with a key (never a password), check the server's host key,
// run one command at a time with input and output. libssh2 underneath.

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace roommate::manager {

struct Target {
  std::string host;
  std::uint16_t port = 22;
  std::string user = "root";
};

struct Output {
  int code = 0;
  std::string out;
  std::string err;
};

enum class SshFail {
  // No TCP connection, or the SSH handshake did not finish.
  unreachable,
  // The server showed another host key than the one pinned.
  host_key_changed,
  // The server did not take the key.
  refused,
  // The key file could not be read (damaged, or a wrong passphrase).
  bad_key,
  // The connection ended, or a command took too long.
  closed,
  // The connection was already gone when a command was to start: the server did not get the command.
  not_started,
};

struct SshError {
  SshFail kind = SshFail::closed;
  std::string text;
};

// Runs commands somewhere: an SSH session, or a fake in tests.
class Runner {
public:
  virtual ~Runner() = default;
  // Runs `command` with `input` on its standard input (then end of input).
  // Fails only when the connection does.
  virtual std::expected<Output, SshError> run(const std::string& command, std::string_view input,
                                              std::chrono::seconds limit) = 0;
  std::expected<Output, SshError> run(const std::string& command, std::string_view input = {}) {
    return run(command, input, std::chrono::seconds(120));
  }
  virtual bool alive() const = 0;
};

// How to log in: a key held by the platform (signs through `sign`), or an OpenSSH key file.
struct Credentials {
  // The public key as SSH puts it on the wire ("ecdsa-sha2-nistp256", curve, point).
  std::string public_blob;
  // Signs `data`; returns the signature as SSH puts it on the wire (for ECDSA: mpint r, mpint s), or
  // nothing when the platform refused (no key, Touch ID cancelled).
  std::function<std::optional<std::string>(std::string_view data)> sign;
  std::string key_file;
  std::string passphrase;
};

class SshSession final : public Runner {
public:
  // Connects and logs in. With `pinned` (a fingerprint, "SHA256:..."), a server showing any other host
  // key is refused before the key is offered; without it, any host key is taken (the first
  // connection) and shown by fingerprint() for the operator to accept.
  static std::expected<std::unique_ptr<SshSession>, SshError> open(const Target& target, const Credentials& creds,
                                                                   const std::string& pinned,
                                                                   std::chrono::seconds timeout);
  ~SshSession() override;
  SshSession(const SshSession&) = delete;
  SshSession& operator=(const SshSession&) = delete;

  const std::string& fingerprint() const { return fingerprint_; }
  bool alive() const override { return !dead_; }
  using Runner::run;
  std::expected<Output, SshError> run(const std::string& command, std::string_view input,
                                      std::chrono::seconds limit) override;

  struct Impl;

private:
  explicit SshSession(std::unique_ptr<Impl> impl, std::string fingerprint);
  std::unique_ptr<Impl> impl_;
  std::string fingerprint_;
  bool dead_ = false;
};

}
