#include "core/wire/auth.hpp"

#include "core/base/base64.hpp"
#include "core/base/text.hpp"

namespace roommate::core::auth {

namespace {
constexpr std::string_view login_label = "roommate-auth-v1";
constexpr std::string_view quic_label = "roommate-quic-v1";
constexpr std::string_view relay_label = "roommate-relay-v1";
constexpr std::string_view relay_host_label = "roommate-relay-host-v1";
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

std::string relay_password(std::span<const std::uint8_t> secret, const RelayServerKey& server_key) {
  return base64::encode(crypto::hmac_sha256(secret, {server_key, crypto::bytes(relay_label)}), true);
}

std::string relay_sign_in_host(const RelayServerKey& server_key, std::string_view domain) {
  const auto digest = crypto::hmac_sha256(server_key, {crypto::bytes(relay_host_label)});
  return hex_encode(std::span(digest).first(8)) + "." + std::string(domain);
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
