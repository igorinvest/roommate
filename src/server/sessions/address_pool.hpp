#pragma once

#include <optional>
#include <vector>

#include "core/base/net.hpp"

namespace roommate::server {

// The addresses inside the tunnel that clients get. The first is the network, the second the server's own,
// the last the broadcast address; none of them is given out.
class AddressPool {
public:
  explicit AddressPool(core::Ipv4Prefix pool);
  // Goes round the whole pool before it gives an address out again.
  std::optional<core::Ipv4> take();
  void give(core::Ipv4 ip);

private:
  core::Ipv4Prefix pool_;
  std::vector<bool> used_;
  std::size_t next_ = 0;
};

}
