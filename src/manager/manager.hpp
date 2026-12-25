#pragma once

// The server manager: the operator's Roommate servers, managed over SSH by running roommated's
// commands. A program (the macOS/iOS app, later the Linux app) sends requests as JSON and shows what
// comes back; every decision is made here. The requests and events are listed in manager.h.

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "manager/ssh.hpp"

namespace roommate::manager {

// A logged-in connection and the host key fingerprint the server showed.
struct SshConnection {
  std::unique_ptr<Runner> runner;
  std::string fingerprint;
};

using Connector = std::function<std::expected<SshConnection, SshError>(
    const Target& target, const Credentials& creds, const std::string& pinned, std::chrono::seconds timeout)>;

// What the platform gives the manager.
struct Host {
  // Answers and news, as JSON. Called from the manager's threads.
  std::function<void(std::string_view json)> event;
  // The device key's public point (0x04, x, y), made on first use; nothing if there is none.
  std::function<std::optional<std::array<std::uint8_t, 65>>()> device_key;
  // Signs `data` with the device key (ECDSA P-256 with SHA-256); the signature in DER, or nothing if
  // refused (Touch ID cancelled).
  std::function<std::optional<std::string>(std::string_view data)> device_sign;
  // Secrets kept on this device only (the Keychain): imported key files.
  std::function<bool(const std::string& name, std::string_view data)> secret_put;
  std::function<std::optional<std::string>(const std::string& name)> secret_get;
  std::function<void(const std::string& name)> secret_delete;
  // How to connect; empty for SSH (tests give a fake).
  Connector connect;
};

class Manager {
 public:
  // Keeps its list of servers in `data_dir`/servers.json. `device_name` labels this device's key on
  // servers ("roommate-app <device_name> <date>").
  Manager(std::filesystem::path data_dir, std::string device_name, Host host);
  ~Manager();
  Manager(const Manager&) = delete;
  Manager& operator=(const Manager&) = delete;

  // Requests that need no network, answered at once.
  std::string query(std::string_view request);
  // Everything else: runs in the background, answered by an event with the request's id.
  void send(std::string_view request);

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

}
