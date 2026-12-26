#include "machine/cover_check.hpp"

#include "messages.hpp"

#include <chrono>
#include <cstdio>

namespace roommated {

namespace {

const char* key_name(roommate::server::CertificateKey k) {
  switch (k) {
    case roommate::server::CertificateKey::ec_p256:
      return "ECDSA P-256";
    case roommate::server::CertificateKey::ec_p384:
      return "ECDSA P-384";
    case roommate::server::CertificateKey::rsa2048:
      return "RSA 2048";
    case roommate::server::CertificateKey::rsa3072:
      return "RSA 3072";
    case roommate::server::CertificateKey::rsa4096:
      return "RSA 4096";
    case roommate::server::CertificateKey::ed25519:
      return "Ed25519";
    default:
      return "unknown";
  }
}

const char* group_name(std::uint16_t g) {
  switch (g) {
    case 0x11ec:
      return "X25519MLKEM768";
    case 0x001d:
      return "X25519";
    case 0x0017:
      return "P-256";
    case 0x0018:
      return "P-384";
    default:
      return "other";
  }
}

}

CoverVerdict check_cover(const std::string& host, std::uint16_t port, const std::string& sni) {
  CoverVerdict v;
  char buf[512];
  auto r = roommate::server::probe_target(host, port, sni, std::chrono::seconds(10));
  if (!r) {
    std::snprintf(buf, sizeof(buf), "FAIL  could not complete a TLS handshake with %s:%u: %s\n", host.c_str(), port,
                  roommate::app::errc_text(r.error()));
    v.report = buf;
    return v;
  }
  v.reached = true;
  v.profile = *r;
  auto line = [&](bool ok, const std::string& what) {
    v.report += (ok ? "ok    " : "WARN  ") + what + "\n";
    v.warnings += ok ? 0 : 1;
  };
  std::string addrs;
  for (const auto& a : r->addresses) {
    addrs += (addrs.empty() ? "" : " ") + a;
  }
  v.report += "      addresses: " + addrs + "\n";
  line(r->version == 0x0304, std::string("TLS version ") + (r->version == 0x0304 ? "1.3" : "below 1.3"));
  line(r->group == 0x11ec || r->group == 0x001d, std::string("key exchange ") + group_name(r->group));
  std::snprintf(buf, sizeof(buf), "cipher suite 0x%04x", r->cipher);
  line(r->cipher == 0x1301 || r->cipher == 0x1302 || r->cipher == 0x1303, buf);
  line(r->alpn == "h2", "ALPN " + (r->alpn.empty() ? std::string("none") : r->alpn));
  line(r->verified, std::string("certificate ") + (r->verified ? "valid for " : "NOT valid for ") + sni);
  std::snprintf(buf, sizeof(buf), "      certificate chain: %zu certificates, %zu bytes, %s key\n", r->chain_count,
                r->chain_bytes, key_name(r->key));
  v.report += buf;
  line(r->handshake_ms + r->connect_ms < 300, "latency: connect " + std::to_string(r->connect_ms) + " ms, handshake " +
                                                  std::to_string(r->handshake_ms) + " ms");
  v.report += "      check yourself: the addresses above should be in the same network (ASN) as this server\n";
  v.report += v.warnings == 0 ? "suitable\n" : "usable only with care\n";
  return v;
}

}
