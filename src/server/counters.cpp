#include "server/counters.hpp"

namespace roommate::server {

ServerStats Counters::read(const DnsCounters& dns) const {
  return ServerStats{
      .tun_packets_in = tun_packets_in.get(),
      .tun_bytes_in = tun_bytes_in.get(),
      .tun_packets_out = tun_packets_out.get(),
      .tun_bytes_out = tun_bytes_out.get(),
      .dropped = dropped.get(),
      .sessions = sessions.get(),
      .logins_ok = logins_ok.get(),
      .logins_rejected = logins_rejected.get(),
      .quic_connections = quic_opened.get(),
      .quic_ignored = quic_ignored.get(),
      .dropped_policy = dropped_policy.get(),
      .dns_queries = dns.queries.get(),
      .dns_refused = dns.refused.get(),
      .dns_failed = dns.failed.get(),
      .fake_ips = dns.fake_ips.get(),
      .reality_accepted = reality_accepted.get(),
      .reality_relayed = reality_relayed.get(),
      .shaping_bytes = shaping_bytes.get(),
      .shaping_padding = shaping_padding.get(),
      .streams = streams.get(),
      .streams_refused = streams_refused.get(),
      .streams_open = streams_open.get(),
  };
}

}
