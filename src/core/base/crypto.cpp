#include "core/base/crypto.hpp"

#include <string_view>

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

namespace roommate::core::crypto {

Digest sha256(std::span<const std::uint8_t> data) {
  Digest d{};
  SHA256(data.data(), data.size(), d.data());
  return d;
}

Digest hmac_sha256(std::span<const std::uint8_t> key, std::initializer_list<std::span<const std::uint8_t>> parts) {
  HMAC_CTX ctx;
  HMAC_CTX_init(&ctx);
  HMAC_Init_ex(&ctx, key.data(), key.size(), EVP_sha256(), nullptr);
  for (auto p : parts) {
    HMAC_Update(&ctx, p.data(), p.size());
  }
  Digest d{};
  unsigned len = 0;
  HMAC_Final(&ctx, d.data(), &len);
  HMAC_CTX_cleanup(&ctx);
  return d;
}

void random_bytes(std::span<std::uint8_t> out) { RAND_bytes(out.data(), out.size()); }

std::uint64_t random_u64() {
  std::uint64_t v = 0;
  RAND_bytes(reinterpret_cast<std::uint8_t*>(&v), sizeof(v));
  return v;
}

bool equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept {
  return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

std::span<const std::uint8_t> bytes(std::string_view s) noexcept {
  return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

}
