#pragma once

#include <uv.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "client/platform.hpp"
#include "platform/linux/tun.hpp"

namespace roommate::platform::lnx {

std::vector<core::Ipv4Prefix> ranges_to_prefixes(const std::vector<core::capsule::IpRange>& ranges);

class StateFile {
public:
  explicit StateFile(std::filesystem::path path) : path_(std::move(path)) {}
  void add(const std::string& line);
  void remove(const std::string& line);
  const std::filesystem::path& path() const noexcept { return path_; }

private:
  std::filesystem::path path_;
};

core::Status cleanup_from_state(const std::filesystem::path& state);

class ClientPacketIO final : public client::PacketIO {
public:
  explicit ClientPacketIO(std::string name) : name_(std::move(name)) {}
  core::Result<int> open(unsigned mtu) override;
  void close() override;
  std::string name() const override { return actual_; }

private:
  std::string name_;
  std::string actual_;
  int fd_ = -1;
};

class ClientNetwork final : public client::NetworkSettings {
public:
  explicit ClientNetwork(std::shared_ptr<StateFile> state) : state_(std::move(state)) {}
  core::Status apply(const std::string& ifname, const client::TunnelConfig& cfg) override;
  core::Status update_routes(const std::string& ifname, const std::vector<core::capsule::IpRange>& routes) override;
  std::vector<core::Ipv4> system_dns() override;
  core::Status network_changed() override;
  void revert() override;

private:
  core::Status set_routes(const std::string& ifname, std::vector<core::Ipv4Prefix> next);

  std::vector<core::Ipv4Prefix> applied_;
  bool ipv6_blocked_ = false;
  core::Status apply_dns(const std::string& ifname, const std::vector<core::Ipv4>& dns);
  std::shared_ptr<StateFile> state_;
  std::string resolv_backup_;
  std::vector<core::Ipv4> own_dns_;
  std::string resolved_link_;
};

class ClientProtect final : public client::SocketProtect {
public:
  explicit ClientProtect(std::shared_ptr<StateFile> state) : state_(std::move(state)) {}
  core::Status protect_endpoint(core::Ipv4 server) override;
  core::Status reprotect(core::Ipv4 server) override;
  void release() override;

private:
  std::shared_ptr<StateFile> state_;
  std::vector<std::pair<core::Ipv4, RouteInfo>> routes_;
};

class ClientNetWatch final : public client::NetWatch {
public:
  ~ClientNetWatch() override;
  core::Status start(core::Loop& loop, std::function<void()> on_change) override;
  void stop() override;

private:
  void on_readable();

  int fd_ = -1;
  uv_poll_t* poll_ = nullptr;
  std::unique_ptr<core::Timer> debounce_;
  std::function<void()> on_change_;
};

}
