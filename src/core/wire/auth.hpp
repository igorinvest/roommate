#pragma once

#include <array>
#include <cstdint>
#include <span>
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

bool valid_token_format(std::string_view token) noexcept;

}
