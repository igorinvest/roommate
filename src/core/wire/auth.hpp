#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "core/base/crypto.hpp"

namespace roommate::core::auth {

inline constexpr std::size_t nonce_size = 32;
inline constexpr std::size_t secret_size = 32;
inline constexpr std::size_t session_id_size = 16;
inline constexpr std::size_t token_length = 32;

using Nonce = std::array<std::uint8_t, nonce_size>;
using SessionId = std::array<std::uint8_t, session_id_size>;

crypto::Digest login_proof(std::span<const std::uint8_t> secret, std::span<const std::uint8_t> nonce,
                           std::string_view token);

bool verify_login(std::span<const std::uint8_t> secret, std::span<const std::uint8_t> nonce, std::string_view token,
                  std::span<const std::uint8_t> proof);

crypto::Digest quic_session_proof(std::span<const std::uint8_t> secret, std::span<const std::uint8_t> session_id);

// The relay (an HTTPS proxy for browsers). Its key is made from the user's secret and a key only the server has, so
// the secret itself is never sent. A browser signs in with the user's token as the name and this as the password.
using RelayServerKey = std::array<std::uint8_t, 32>;
std::string relay_password(std::span<const std::uint8_t> secret, const RelayServerKey& server_key);
// The one host name for which the relay asks for a password. Only users know it.
std::string relay_sign_in_host(const RelayServerKey& server_key, std::string_view domain);

bool valid_token_format(std::string_view token) noexcept;

}
