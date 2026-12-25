#include "conn_impl.hpp"

namespace roommate::core::quic {

Result<std::string> packet_dcid(std::span<const std::uint8_t> pkt) {
  ngtcp2_version_cid vc;
  const int rv = ngtcp2_pkt_decode_version_cid(&vc, pkt.data(), pkt.size(), scid_len);
  if (rv != 0) {
    return fail(Errc::malformed);
  }
  return std::string(reinterpret_cast<const char*>(vc.dcid), vc.dcidlen);
}

Result<Initial> parse_initial(std::span<const std::uint8_t> pkt) {
  ngtcp2_pkt_hd hd;
  if (ngtcp2_accept(&hd, pkt.data(), pkt.size()) != 0) {
    return fail(Errc::malformed);
  }
  Initial out;
  out.dcid = cid_key(hd.dcid);
  if (hd.tokenlen > 0) {
    out.token.assign(hd.token, hd.token + hd.tokenlen);
  }
  return out;
}

}
