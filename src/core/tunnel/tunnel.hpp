#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "core/wire/capsule.hpp"
#include "core/base/errc.hpp"
#include "core/io/loop.hpp"
#include "core/tunnel/shaping.hpp"

namespace roommate::core {

class Pipe {
public:
  virtual ~Pipe() = default;
  virtual void send_control(std::span<const std::uint8_t> capsules) = 0;
  virtual bool send_packet(std::span<const std::uint8_t> packet, std::size_t padding) = 0;
  virtual void set_batch_shaper(std::function<std::size_t(std::size_t)>) {}
};

struct TunnelCallbacks {
  std::function<void(std::span<const std::uint8_t>)> on_packet;
  std::function<void(std::vector<capsule::AssignedAddress>)> on_address_assign;
  std::function<void(std::vector<capsule::IpRange>)> on_routes;
};

struct TunnelStats {
  std::uint64_t packets_out = 0;
  std::uint64_t bytes_out = 0;
  std::uint64_t packets_in = 0;
  std::uint64_t bytes_in = 0;
  std::uint64_t dropped_out = 0;
  std::uint64_t dropped_in = 0;
  std::uint64_t malformed = 0;
};

class Tunnel {
public:
  explicit Tunnel(TunnelCallbacks cb, std::shared_ptr<TrafficShaping> shaping = nullptr);

  void set_pipe(Pipe* pipe);
  Pipe* pipe() const noexcept { return pipe_; }

  bool send_packet(std::span<const std::uint8_t> packet);
  void send_address_assign(std::span<const capsule::AssignedAddress> addrs);
  void send_routes(std::span<const capsule::IpRange> ranges);

  Status on_message(std::span<const std::uint8_t> msg);
  Status on_capsule(capsule::View c);
  Status on_datagram(std::span<const std::uint8_t> payload);

  const TunnelStats& stats() const noexcept { return stats_; }
  ShapingCounters shaping_counters() const { return shaping_->counters(); }
  TrafficShaping& shaping() noexcept { return *shaping_; }

private:
  TunnelCallbacks cb_;
  std::shared_ptr<TrafficShaping> shaping_;
  Pipe* pipe_ = nullptr;
  TunnelStats stats_;
};

class WsPipe final : public Pipe {
public:
  using SendFn = std::function<bool(std::span<const std::uint8_t>)>;

  WsPipe(Loop& loop, SendFn send, std::uint64_t padding_type = capsule::default_padding_type,
         std::size_t flush_bytes = 16384);
  ~WsPipe() override;

  void send_control(std::span<const std::uint8_t> capsules) override;
  bool send_packet(std::span<const std::uint8_t> packet, std::size_t padding) override;
  void set_batch_shaper(std::function<std::size_t(std::size_t)> f) override { shaper_ = std::move(f); }
  void flush();


private:
  SendFn send_;
  std::uint64_t padding_type_;
  std::size_t flush_bytes_;
  std::function<std::size_t(std::size_t)> shaper_;
  std::vector<std::uint8_t> buf_;
  Timer timer_;
  bool armed_ = false;
};

}
