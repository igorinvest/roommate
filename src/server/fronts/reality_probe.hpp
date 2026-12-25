#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "core/base/errc.hpp"

namespace roommate::server {

enum class CertificateKey : std::uint8_t { unknown, ec_p256, ec_p384, rsa2048, rsa3072, rsa4096, ed25519 };

struct TargetProfile {
  std::uint16_t version = 0;
  std::uint16_t group = 0;
  std::uint16_t cipher = 0;
  std::string alpn;
  std::size_t chain_count = 0;
  std::size_t chain_bytes = 0;
  CertificateKey key = CertificateKey::unknown;
  bool verified = false;
  unsigned connect_ms = 0;
  unsigned handshake_ms = 0;
  std::vector<std::string> addresses;
  std::vector<std::string> names;  // in the certificate
};

// With an empty sni no site is named: the server shows its default one, and `verified` says nothing about a name.
core::Result<TargetProfile> probe_target(const std::string& host, std::uint16_t port, const std::string& sni,
                                         std::chrono::milliseconds timeout);

}
