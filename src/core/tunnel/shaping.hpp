#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

#include "core/wire/packet.hpp"

namespace roommate::core {

enum class Direction : std::uint8_t { to_peer = 0, from_peer = 1 };

struct ShapingCounters {
  std::uint64_t bytes = 0;
  std::uint64_t padding = 0;
  std::uint64_t handshake_packets = 0;
  std::uint64_t batches = 0;
  std::uint64_t skipped = 0;
};

class TrafficShaping {
public:
  virtual ~TrafficShaping() = default;
  virtual std::size_t padding_for(const packet::Meta& meta, Direction dir) = 0;
  virtual void observe(const packet::Meta&, Direction) {}
  virtual std::size_t batch_padding(std::size_t) { return 0; }
  // Stream mode: padding to send with write number `index` of `n` bytes on one TCP stream.
  virtual std::size_t stream_padding(std::size_t /*index*/, std::size_t /*n*/) { return 0; }
  virtual ShapingCounters counters() const { return {}; }
};

using ShapingFactory = std::function<std::shared_ptr<TrafficShaping>()>;

std::shared_ptr<TrafficShaping> make_shaping_off();

struct ShapingParams {
  std::size_t quantum = 64;
  std::size_t handshake_packets = 10;
  std::size_t handshake_floor = 1200;
  std::size_t handshake_jitter = 64;
  std::size_t small_batch = 224;
  std::size_t max_flows = 4096;
  std::size_t burst_bytes = 65536;
  // The part of burst_bytes that only the start of a connection may use. Rounding the many small packets
  // of a large transfer would otherwise use up everything, and new connections would go without.
  std::size_t handshake_reserve = 49152;
  std::size_t window_bytes = 4u << 20;
  unsigned budget_percent = 25;
  // Stream writes this large or larger are bulk: TLS records are full anyway, nothing to hide.
  std::size_t stream_bulk = 16384;
};

ShapingParams shaping_params(std::span<const std::uint8_t> seed);

std::shared_ptr<TrafficShaping> make_shaping_reality(ShapingParams params);

}
