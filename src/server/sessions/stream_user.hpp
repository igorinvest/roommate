#pragma once

#include <cstdint>
#include <string>

#include "server/policy/catalog_index.hpp"

namespace roommate::server {

// The user a TCP stream belongs to: what they may reach, and what they moved.
struct StreamUser {
  std::string user_id;
  Selection selection;
  // Stream payload: from the client to sockets, and from sockets to the client.
  std::uint64_t stream_up = 0;
  std::uint64_t stream_down = 0;
};

}
