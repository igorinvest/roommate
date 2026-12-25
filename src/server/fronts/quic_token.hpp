#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "core/wire/auth.hpp"
#include "core/base/errc.hpp"

namespace roommate::server::quic_token {

namespace auth = core::auth;
using core::Result;

inline constexpr std::size_t nonce_size = 16;
inline constexpr std::size_t key_size = 32;
inline constexpr std::size_t size = 1 + auth::session_id_size + 8 + nonce_size + 32;
inline constexpr std::uint64_t default_lifetime_s = 60;

using Nonce = std::array<std::uint8_t, nonce_size>;
using Key = std::array<std::uint8_t, key_size>;

struct Claims {
  std::uint8_t shard = 0;
  auth::SessionId session{};
  std::uint64_t expiry = 0;
  Nonce nonce{};
};

class TokenCache {
public:
  virtual ~TokenCache() = default;
  virtual bool insert(const Nonce& nonce, std::uint64_t expiry, std::uint64_t now) = 0;
};

class MemoryReplayCache final : public TokenCache {
public:
  bool insert(const Nonce& nonce, std::uint64_t expiry, std::uint64_t now) override;
  std::size_t size() const noexcept { return seen_.size(); }

private:
  struct Hash {
    std::size_t operator()(const Nonce& n) const noexcept;
  };
  std::unordered_map<Nonce, std::uint64_t, Hash> seen_;
  std::uint64_t next_purge_ = 0;
};

std::vector<std::uint8_t> mint(std::span<const std::uint8_t> key, std::uint8_t shard, const auth::SessionId& session,
                               std::uint64_t expiry);

Result<Claims> peek(std::span<const std::uint8_t> token);

Result<Claims> verify(std::span<const std::uint8_t> key, std::span<const std::uint8_t> token, std::uint64_t now,
                      TokenCache& replay);

}
