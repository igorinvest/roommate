#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/tunnel/shaping.hpp"
#include "log/log.hpp"

// What the server needs from the program that runs it.

namespace roommate::server {

struct TunRequest {
  std::string name;
  core::Ipv4Prefix addr;
  std::optional<core::Ipv6Prefix> addr6;  // when clients may have IPv6
  unsigned mtu = 1280;
};

class NetSetup {
public:
  virtual ~NetSetup() = default;
  virtual core::Result<int> open_tun(const TunRequest& req) = 0;
  virtual void close_tun(int fd) = 0;
  // Whether IPv6 works now: this machine has it, and so does the open tunnel interface.
  virtual bool ipv6() { return false; }
};

struct UserRecord {
  std::string user_id;
  std::vector<std::uint8_t> secret;
  bool enabled = true;
};

class AuthProvider {
public:
  virtual ~AuthProvider() = default;
  virtual std::optional<UserRecord> lookup(std::string_view token) = 0;
  // Whether the user may still have a session: known and enabled. Asked by Server::users_changed
  // for each connected user.
  virtual bool active(std::string_view user_id) = 0;
};

struct CatalogService {
  std::string id;
  std::string name;
  std::vector<std::string> domains;
  std::vector<core::Prefix> prefixes;
  bool reviewed = false;
  bool selected = true;
};

struct Catalog {
  std::string version;
  std::vector<CatalogService> services;
};

class DestinationPolicy {
public:
  virtual ~DestinationPolicy() = default;
  virtual std::shared_ptr<const Catalog> catalog() = 0;
};

struct ServerHooks {
  std::shared_ptr<NetSetup> net;
  std::shared_ptr<AuthProvider> auth;
  core::ShapingFactory shaping;
  log::LogSink log;
  std::shared_ptr<DestinationPolicy> policy;
};

}
