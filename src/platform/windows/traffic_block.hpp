#pragma once

#include <cstdint>
#include <memory>

#include "core/base/errc.hpp"

namespace roommate::platform::win {

// Stops what would go around the tunnel while it is to carry everything. Windows drops these rules when this
// process ends, however it ends.
class TrafficBlock {
public:
  struct What {
    // Lookups on any interface but the tunnel's, by any program but this one.
    bool dns = false;
    // IPv6 beyond the local network.
    bool ipv6 = false;

    bool operator==(const What&) const = default;
  };

  // `tunnel`: the LUID of the tunnel's interface.
  static core::Result<std::unique_ptr<TrafficBlock>> start(std::uint64_t tunnel, What what);
  ~TrafficBlock();
  TrafficBlock(const TrafficBlock&) = delete;
  TrafficBlock& operator=(const TrafficBlock&) = delete;

private:
  explicit TrafficBlock(void* engine) : engine_(engine) {}

  void* engine_;
};

}
