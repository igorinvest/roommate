#pragma once

#include <uv.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "client/platform.hpp"
#include "platform/macos/dns.hpp"
#include "platform/macos/route.hpp"

namespace roommate::platform::mac {

class StateFile {
public:
  explicit StateFile(std::filesystem::path path) : path_(std::move(path)) {}
  void add(const std::string& line);
  void remove(const std::string& line);
  const std::filesystem::path& path() const noexcept { return path_; }

private:
  std::filesystem::path path_;
};

core::Status cleanup_from_state(const std::filesystem::path& state, const std::string& tag);

class ClientPacketIO final : public client::PacketIO {
public:
  core::Result<int> open(unsigned mtu) override;
  void close() override;
  std::string name() const override { return name_; }
  long read(int fd, std::span<std::uint8_t> out) override;
  bool write(int fd, std::span<const std::uint8_t> packet) override;

private:
  std::string name_;
  int fd_ = -1;
};

class ClientNetwork final : public client::NetworkSettings {
public:
  ClientNetwork(std::shared_ptr<StateFile> state, std::string tag);
  ~ClientNetwork() override;
  core::Status apply(const std::string& ifname, const client::TunnelConfig& cfg) override;
  core::Status update_routes(const std::string& ifname, const std::vector<core::capsule::IpRange>& routes) override;
  std::vector<core::Ipv4> system_dns() override;
  bool dns_on_loopback() const override { return true; }
  void revert() override;

private:
  core::Status set_routes(const std::string& ifname, const std::vector<core::capsule::IpRange>& routes);

  std::shared_ptr<StateFile> state_;
  std::string tag_;
  std::vector<core::Ipv4Prefix> applied_;
  std::string ifname_;
  bool reject6_ = false;
  std::unique_ptr<DnsOverride> dns_;
};

class ClientProtect final : public client::SocketProtect {
public:
  explicit ClientProtect(std::shared_ptr<StateFile> state) : state_(std::move(state)) {}
  core::Status protect_endpoint(core::Ipv4 server) override;
  core::Status reprotect(core::Ipv4 server) override;
  void release() override;

private:
  core::Status add(core::Ipv4 server, const Gateway& gw);

  std::shared_ptr<StateFile> state_;
  std::vector<std::pair<core::Ipv4, Gateway>> routes_;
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
