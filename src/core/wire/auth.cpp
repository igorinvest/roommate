#include "core/wire/auth.hpp"

namespace roommate::core::auth {

namespace {
constexpr std::string_view login_label = "roommate-auth-v1";
constexpr std::string_view quic_label = "roommate-quic-v1";
}

crypto::Digest login_proof(std::span<const std::uint8_t> secret, std::span<const std::uint8_t> nonce,
                           std::string_view token) {
  return crypto::hmac_sha256(secret, {nonce, crypto::bytes(token), crypto::bytes(login_label)});
}

bool verify_login(std::span<const std::uint8_t> secret, std::span<const std::uint8_t> nonce, std::string_view token,
                  std::span<const std::uint8_t> proof) {
  auto expect = login_proof(secret, nonce, token);
  return crypto::equal(expect, proof);
}

crypto::Digest quic_session_proof(std::span<const std::uint8_t> secret, std::span<const std::uint8_t> session_id) {
  return crypto::hmac_sha256(secret, {session_id, crypto::bytes(quic_label)});
}

bool valid_token_format(std::string_view token) noexcept {
  if (token.size() != token_length) {
    return false;
  }
  for (char c : token) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) {
      return false;
    }
  }
  return true;
}

}
