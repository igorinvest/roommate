#pragma once

#include "server/counter.hpp"
#include "server/dns/dns_proxy.hpp"
#include "server/stats.hpp"

namespace roommate::server {

struct Counters {
  Counter tun_packets_in;
  Counter tun_bytes_in;
  Counter tun_packets_out;
  Counter tun_bytes_out;
  Counter dropped;
  Counter dropped_policy;

  Counter sessions;
  Counter logins_ok;
  Counter logins_rejected;
  Counter shaping_bytes;
  Counter shaping_padding;

  Counter streams;
  Counter streams_refused;
  Counter streams_open;

  Counter quic_opened;
  Counter quic_ignored;
  Counter reality_accepted;
  Counter reality_relayed;

  ServerStats read(const DnsCounters& dns) const;
};

}
