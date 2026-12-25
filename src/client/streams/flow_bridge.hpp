#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "client/platform.hpp"
#include "core/base/errc.hpp"
#include "core/io/loop.hpp"

namespace roommate::client {

class FlowBridge : public std::enable_shared_from_this<FlowBridge> {
public:
  using Deliver = std::function<void(std::span<const std::uint8_t>)>;

  static constexpr std::size_t inbound_limit = 4u << 20;
  static constexpr std::size_t outbound_limit = 1u << 20;
  static constexpr std::size_t max_packet = 65535;

  static std::shared_ptr<FlowBridge> create(core::Loop& loop, std::shared_ptr<PacketFlow> flow, Deliver deliver);
  FlowBridge(const FlowBridge&) = delete;
  FlowBridge& operator=(const FlowBridge&) = delete;

  core::Status start(unsigned mtu);
  void send(std::span<const std::uint8_t> packet);
  void close();
  std::uint64_t dropped() const;

private:
  struct Queue {
    std::vector<std::uint8_t> bytes;
    std::vector<std::size_t> ends;
    void clear() {
      bytes.clear();
      ends.clear();
    }
  };

  FlowBridge(core::Loop& loop, std::shared_ptr<PacketFlow> flow, Deliver deliver);
  void receive(PacketFlow::Packets packets);
  void drain();
  void flush();

  core::Loop* loop_;
  std::shared_ptr<PacketFlow> flow_;
  Deliver deliver_;
  mutable std::mutex mutex_;
  bool open_ = false;
  bool drain_posted_ = false;
  std::uint64_t dropped_ = 0;
  Queue in_;
  Queue taken_;
  Queue out_;
  bool flush_posted_ = false;
};

}
