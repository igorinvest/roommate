#include "core/base/pin.hpp"

#include <array>
#include <memory>

#include <openssl/bytestring.h>
#include <openssl/evp.h>
#include <openssl/mem.h>
#include <openssl/pool.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include "core/base/base64.hpp"
#include "core/base/net.hpp"

namespace roommate::core {

namespace {

int pin_index() {
  static const int index = SSL_CTX_get_ex_new_index(
      0, nullptr, nullptr, nullptr,
      [](void*, void* ptr, CRYPTO_EX_DATA*, int, long, void*) { delete static_cast<std::string*>(ptr); });
  return index;
}

ssl_verify_result_t check_pin(SSL* ssl, std::uint8_t* alert) {
  const auto* want = static_cast<const std::string*>(SSL_CTX_get_ex_data(SSL_get_SSL_CTX(ssl), pin_index()));
  const STACK_OF(CRYPTO_BUFFER)* chain = SSL_get0_peer_certificates(ssl);
  if (want != nullptr && chain != nullptr && sk_CRYPTO_BUFFER_num(chain) > 0) {
    const bssl::UniquePtr<X509> leaf(X509_parse_from_buffer(sk_CRYPTO_BUFFER_value(chain, 0)));
    if (leaf && certificate_pin(leaf.get()) == *want) {
      return ssl_verify_ok;
    }
  }
  *alert = SSL_AD_BAD_CERTIFICATE;
  return ssl_verify_invalid;
}

}

std::string certificate_pin(const X509* cert) {
  std::uint8_t* der = nullptr;
  const int len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
  if (len <= 0) {
    return {};
  }
  const bssl::UniquePtr<std::uint8_t> owned(der);
  std::array<std::uint8_t, SHA256_DIGEST_LENGTH> hash{};
  SHA256(der, static_cast<std::size_t>(len), hash.data());
  return base64::encode(hash, true);
}

bool valid_pin(std::string_view pin) {
  const auto raw = base64::decode(pin);
  return raw && raw->size() == SHA256_DIGEST_LENGTH && base64::encode(*raw, true) == pin;
}

bool accept_only(SSL_CTX* ctx, std::string_view pin) {
  auto kept = std::make_unique<std::string>(pin);
  if (SSL_CTX_set_ex_data(ctx, pin_index(), kept.get()) != 1) {
    return false;
  }
  kept.release();
  SSL_CTX_set_custom_verify(ctx, SSL_VERIFY_PEER, check_pin);
  return true;
}

bool sendable_name(std::string_view name) { return !name.empty() && !Ipv4::parse(name); }

}
