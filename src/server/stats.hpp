#pragma once

#include <cstdint>
#include <string>

// What the server counts.

namespace roommate::server {

struct ServerStats {
  std::uint64_t tun_packets_in = 0;
  std::uint64_t tun_bytes_in = 0;
  std::uint64_t tun_packets_out = 0;
  std::uint64_t tun_bytes_out = 0;
  std::uint64_t dropped = 0;
  std::uint64_t sessions = 0;
  std::uint64_t logins_ok = 0;
  std::uint64_t logins_rejected = 0;
  std::uint64_t quic_connections = 0;
  std::uint64_t quic_ignored = 0;
  std::uint64_t dropped_policy = 0;
  std::uint64_t dns_queries = 0;
  std::uint64_t dns_refused = 0;
  std::uint64_t dns_failed = 0;
  std::uint64_t fake_ips = 0;
  std::uint64_t reality_accepted = 0;
  std::uint64_t reality_relayed = 0;
  std::uint64_t shaping_bytes = 0;
  std::uint64_t shaping_padding = 0;
  std::uint64_t streams = 0;
  std::uint64_t streams_refused = 0;
  std::uint64_t streams_open = 0;
};

// What one user moved through the server since it started, closed sessions included. `up` is from
// the client, `down` to it; both count tunnel packets and TCP stream payload.
struct UserTraffic {
  std::string user_id;
  std::uint64_t up = 0;
  std::uint64_t down = 0;
  // Sessions with a live connection now (not those waiting to resume).
  unsigned connected = 0;
};

}
