#include "server/fronts/quic_token.hpp"

#include <cstring>

#include "core/base/crypto.hpp"

namespace roommate::server::quic_token {

namespace crypto = core::crypto;
using core::Errc;
using core::fail;

namespace {

constexpr std::size_t body_size = size - 32;

std::uint64_t load_be64(const std::uint8_t* p) noexcept {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    v = (v << 8) | p[i];
  }
  return v;
}

void store_be64(std::uint8_t* p, std::uint64_t v) noexcept {
  for (int i = 7; i >= 0; --i) {
    p[i] = static_cast<std::uint8_t>(v & 0xff);
    v >>= 8;
  }
}

}

std::size_t MemoryReplayCache::Hash::operator()(const Nonce& n) const noexcept {
  std::size_t h = 0;
  std::memcpy(&h, n.data(), sizeof(h));
  return h;
}

bool MemoryReplayCache::insert(const Nonce& nonce, std::uint64_t expiry, std::uint64_t now) {
  if (now >= next_purge_) {
    std::erase_if(seen_, [now](const auto& kv) { return kv.second < now; });
    next_purge_ = now + 10;
  }
  return seen_.emplace(nonce, expiry).second;
}

std::vector<std::uint8_t> mint(std::span<const std::uint8_t> key, std::uint8_t shard, const auth::SessionId& session,
                               std::uint64_t expiry) {
  std::vector<std::uint8_t> out(size);
  out[0] = shard;
  std::memcpy(out.data() + 1, session.data(), session.size());
  store_be64(out.data() + 1 + session.size(), expiry);
  crypto::random_bytes(std::span(out).subspan(1 + session.size() + 8, nonce_size));
  auto mac = crypto::hmac_sha256(key, {std::span<const std::uint8_t>(out.data(), body_size)});
  std::memcpy(out.data() + body_size, mac.data(), mac.size());
  return out;
}

Result<Claims> peek(std::span<const std::uint8_t> token) {
  if (token.size() != size) {
    return fail(Errc::malformed);
  }
  Claims c;
  c.shard = token[0];
  std::memcpy(c.session.data(), token.data() + 1, c.session.size());
  c.expiry = load_be64(token.data() + 1 + c.session.size());
  std::memcpy(c.nonce.data(), token.data() + 1 + c.session.size() + 8, nonce_size);
  return c;
}

Result<Claims> verify(std::span<const std::uint8_t> key, std::span<const std::uint8_t> token, std::uint64_t now,
                      TokenCache& replay) {
  auto c = peek(token);
  if (!c) {
    return c;
  }
  auto mac = crypto::hmac_sha256(key, {token.first(body_size)});
  if (!crypto::equal(mac, token.subspan(body_size))) {
    return fail(Errc::auth_failed);
  }
  if (now > c->expiry) {
    return fail(Errc::expired);
  }
  if (!replay.insert(c->nonce, c->expiry, now)) {
    return fail(Errc::replayed);
  }
  return c;
}

}
