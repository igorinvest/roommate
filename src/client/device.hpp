#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "client/platform.hpp"
#include "client/streams/flow_bridge.hpp"
#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/io/poll.hpp"

namespace roommate::client {

// The tunnel on this device: its interface, or the system's packet flow, and the network settings that go
// with it. Undoes what it changed.
class Device {
public:
  using OnPacket = std::function<void(std::span<const std::uint8_t>)>;

  // `platform` must outlive this object.
  Device(core::Loop& loop, const Platform& platform, OnPacket on_packet)
      : loop_(loop), platform_(platform), on_packet_(std::move(on_packet)) {}
  ~Device() { close(); }
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

  // First open(), then configure(): packets come after that. After an error, close().
  core::Status open(unsigned mtu);
  core::Status configure(const TunnelConfig& config);
  core::Status update_routes(const std::vector<core::capsule::IpRange>& routes);
  void write(std::span<const std::uint8_t> pkt);
  void close();

  bool opened() const noexcept { return opened_; }
  // The address set by configure(); nothing before that.
  const std::optional<core::Ipv4>& address() const noexcept { return address_; }
  const std::optional<core::Ipv6>& address6() const noexcept { return address6_; }

private:
  std::string name() const;
  void read();

  core::Loop& loop_;
  const Platform& platform_;
  OnPacket on_packet_;
  bool opened_ = false;
  std::optional<core::Ipv4> address_;
  std::optional<core::Ipv6> address6_;
  // One of the two: a file to read packets from, or the system's flow.
  int fd_ = -1;
  std::unique_ptr<core::Poll> poll_;
  std::shared_ptr<FlowBridge> flow_;
  std::array<std::uint8_t, 65536> buffer_{};
};

}
