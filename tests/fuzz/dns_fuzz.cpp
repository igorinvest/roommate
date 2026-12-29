#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/dns/dns.hpp"
#include "core/wire/packet.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  namespace dns = roommate::core::dns;
  const auto in = std::span(data, size);
  if (auto q = dns::parse_query(in); q && q->question.type == dns::type_a) {
    const dns::Record r{roommate::core::Ipv4{0xc6120001u}, 60};
    auto out = dns::build_answer(*q, dns::Rcode::noerror, std::span(&r, 1));
    auto back = dns::parse_answer(out);
    if (!out.empty() && (!back || back->question.name != q->question.name || back->records.size() != 1)) {
      __builtin_trap();
    }
  }
  (void)dns::parse_answer(in);
  std::vector<std::uint8_t> answer(in.begin(), in.end());
  dns::limit_ttl(answer, 30);
  (void)roommate::core::packet::udp_v4(in);
  return 0;
}
