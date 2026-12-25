#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace roommate::core::reality {

using Key = std::array<std::uint8_t, 32>;
using ShortId = std::array<std::uint8_t, 8>;
using SessionIdBytes = std::array<std::uint8_t, 32>;
using CertMac = std::array<std::uint8_t, 64>;

inline constexpr std::uint8_t stamp_version = 1;

struct KeyPair {
  Key priv{};
  Key pub{};
};

KeyPair generate_key();
std::optional<ShortId> parse_short_id(std::string_view hex);
Key public_key(const Key& priv);

struct Secrets {
  std::array<std::uint8_t, 32> aead{};
  std::array<std::uint8_t, 12> nonce{};
  std::array<std::uint8_t, 32> mac{};
};

std::optional<Secrets> derive(const Key& own_priv, const Key& peer_pub, const Key& client_share);

struct Stamp {
  std::uint8_t version = stamp_version;
  std::uint32_t time = 0;
  ShortId short_id{};
};

SessionIdBytes seal(const Secrets& s, const Key& client_share, const Stamp& stamp);
std::optional<Stamp> open(const Secrets& s, const Key& client_share, std::span<const std::uint8_t> session_id);

CertMac cert_mac(const Secrets& s, std::span<const std::uint8_t> spki);

enum class CertKind : std::uint8_t { ec_p256, ec_p384, rsa2048, rsa3072, rsa4096 };

class CertKey {
public:
  explicit CertKey(CertKind kind = CertKind::ec_p256);
  std::vector<std::uint8_t> issue(std::string_view name, const Secrets& s, std::size_t target_size = 0) const;
  const std::vector<std::uint8_t>& private_der() const noexcept { return priv_; }
  bool valid() const noexcept { return !priv_.empty(); }
  CertKind kind() const noexcept { return kind_; }
  int pkey_type() const noexcept;

private:
  std::vector<std::uint8_t> build(std::string_view name, const Secrets& s, std::size_t pad) const;

  CertKind kind_;
  std::vector<std::uint8_t> priv_;
};

bool verify_cert(std::span<const std::uint8_t> der, const Secrets& s);

class ReplayCache {
public:
  explicit ReplayCache(std::chrono::seconds window, std::size_t capacity = 1u << 20)
      : window_(window), capacity_(capacity) {}

  bool insert(const SessionIdBytes& id, std::chrono::steady_clock::time_point now);
  std::size_t size() const noexcept { return seen_.size(); }

private:
  struct Hash {
    std::size_t operator()(const SessionIdBytes& b) const noexcept;
  };
  struct Entry {
    SessionIdBytes id;
    std::chrono::steady_clock::time_point at;
  };
  std::chrono::seconds window_;
  std::size_t capacity_;
  std::deque<Entry> order_;
  std::unordered_set<SessionIdBytes, Hash> seen_;
};

}
