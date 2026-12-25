#include "core/reality/reality.hpp"

#include <cstring>

#include <openssl/aead.h>
#include <openssl/bytestring.h>
#include <openssl/curve25519.h>
#include <openssl/digest.h>
#include <openssl/ec.h>
#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/hkdf.h>
#include <openssl/hmac.h>
#include <openssl/mem.h>
#include <openssl/nid.h>
#include <openssl/obj.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include "core/base/crypto.hpp"
#include "core/base/text.hpp"

namespace roommate::core::reality {

namespace {

constexpr std::array<std::uint8_t, 8> info{0x52, 0x1f, 0x9c, 0x04, 0xd7, 0x3a, 0x6e, 0xb1};
constexpr std::size_t plain_size = 16;
constexpr std::size_t tag_size = 16;
constexpr long cert_days = 30;

}

KeyPair generate_key() {
  KeyPair k;
  X25519_keypair(k.pub.data(), k.priv.data());
  return k;
}

Key public_key(const Key& priv) {
  Key pub{};
  X25519_public_from_private(pub.data(), priv.data());
  return pub;
}

std::optional<Secrets> derive(const Key& own_priv, const Key& peer_pub, const Key& client_share) {
  std::array<std::uint8_t, 32> shared{};
  if (X25519(shared.data(), own_priv.data(), peer_pub.data()) != 1) {
    return std::nullopt;
  }
  std::array<std::uint8_t, 76> okm{};
  const int ok = HKDF(okm.data(), okm.size(), EVP_sha256(), shared.data(), shared.size(), client_share.data(),
                      client_share.size(), info.data(), info.size());
  OPENSSL_cleanse(shared.data(), shared.size());
  if (ok != 1) {
    return std::nullopt;
  }
  Secrets s;
  std::memcpy(s.aead.data(), okm.data(), 32);
  std::memcpy(s.nonce.data(), okm.data() + 32, 12);
  std::memcpy(s.mac.data(), okm.data() + 44, 32);
  OPENSSL_cleanse(okm.data(), okm.size());
  return s;
}

SessionIdBytes seal(const Secrets& s, const Key& client_share, const Stamp& stamp) {
  std::array<std::uint8_t, plain_size> plain{};
  plain[0] = stamp.version;
  plain[4] = static_cast<std::uint8_t>(stamp.time >> 24);
  plain[5] = static_cast<std::uint8_t>(stamp.time >> 16);
  plain[6] = static_cast<std::uint8_t>(stamp.time >> 8);
  plain[7] = static_cast<std::uint8_t>(stamp.time);
  std::memcpy(plain.data() + 8, stamp.short_id.data(), stamp.short_id.size());
  SessionIdBytes out{};
  EVP_AEAD_CTX ctx;
  EVP_AEAD_CTX_zero(&ctx);
  std::size_t len = 0;
  if (EVP_AEAD_CTX_init(&ctx, EVP_aead_aes_256_gcm(), s.aead.data(), s.aead.size(), tag_size, nullptr) != 1 ||
      EVP_AEAD_CTX_seal(&ctx, out.data(), &len, out.size(), s.nonce.data(), s.nonce.size(), plain.data(),
                        plain.size(), client_share.data(), client_share.size()) != 1 ||
      len != out.size()) {
    crypto::random_bytes(out);
  }
  EVP_AEAD_CTX_cleanup(&ctx);
  return out;
}

std::optional<Stamp> open(const Secrets& s, const Key& client_share, std::span<const std::uint8_t> session_id) {
  if (session_id.size() != plain_size + tag_size) {
    return std::nullopt;
  }
  std::array<std::uint8_t, plain_size> plain{};
  EVP_AEAD_CTX ctx;
  EVP_AEAD_CTX_zero(&ctx);
  std::size_t len = 0;
  const bool ok =
      EVP_AEAD_CTX_init(&ctx, EVP_aead_aes_256_gcm(), s.aead.data(), s.aead.size(), tag_size, nullptr) == 1 &&
      EVP_AEAD_CTX_open(&ctx, plain.data(), &len, plain.size(), s.nonce.data(), s.nonce.size(), session_id.data(),
                        session_id.size(), client_share.data(), client_share.size()) == 1 &&
      len == plain.size();
  EVP_AEAD_CTX_cleanup(&ctx);
  if (!ok || plain[1] != 0 || plain[2] != 0 || plain[3] != 0) {
    return std::nullopt;
  }
  Stamp st;
  st.version = plain[0];
  st.time = (std::uint32_t{plain[4]} << 24) | (std::uint32_t{plain[5]} << 16) | (std::uint32_t{plain[6]} << 8) |
            plain[7];
  std::memcpy(st.short_id.data(), plain.data() + 8, st.short_id.size());
  return st;
}

CertMac cert_mac(const Secrets& s, std::span<const std::uint8_t> spki) {
  CertMac out{};
  unsigned len = 0;
  HMAC(EVP_sha512(), s.mac.data(), s.mac.size(), spki.data(), spki.size(), out.data(), &len);
  return out;
}

namespace {

std::vector<std::uint8_t> spki_of(EVP_PKEY* key) {
  std::vector<std::uint8_t> out;
  std::uint8_t* buf = nullptr;
  const int len = i2d_PUBKEY(key, &buf);
  if (len > 0 && buf != nullptr) {
    out.assign(buf, buf + len);
  }
  OPENSSL_free(buf);
  return out;
}

bssl::UniquePtr<EVP_PKEY> load_private(const std::vector<std::uint8_t>& der) {
  CBS cbs;
  CBS_init(&cbs, der.data(), der.size());
  bssl::UniquePtr<EVP_PKEY> key(EVP_parse_private_key(&cbs));
  if (key && CBS_len(&cbs) != 0) {
    key.reset();
  }
  return key;
}

}

CertKey::CertKey(CertKind kind) : kind_(kind) {
  bssl::UniquePtr<EVP_PKEY> key(EVP_PKEY_new());
  if (!key) {
    return;
  }
  if (kind == CertKind::ec_p256 || kind == CertKind::ec_p384) {
    bssl::UniquePtr<EC_KEY> ec(
        EC_KEY_new_by_curve_name(kind == CertKind::ec_p256 ? NID_X9_62_prime256v1 : NID_secp384r1));
    if (!ec || EC_KEY_generate_key(ec.get()) != 1 || EVP_PKEY_assign_EC_KEY(key.get(), ec.release()) != 1) {
      return;
    }
  } else {
    const int bits = kind == CertKind::rsa2048 ? 2048 : kind == CertKind::rsa3072 ? 3072 : 4096;
    bssl::UniquePtr<RSA> rsa(RSA_new());
    bssl::UniquePtr<BIGNUM> e(BN_new());
    if (!rsa || !e || BN_set_word(e.get(), RSA_F4) != 1 || RSA_generate_key_ex(rsa.get(), bits, e.get(), nullptr) != 1 ||
        EVP_PKEY_assign_RSA(key.get(), rsa.release()) != 1) {
      return;
    }
  }
  CBB cbb;
  std::uint8_t* buf = nullptr;
  std::size_t len = 0;
  if (CBB_init(&cbb, 256) == 1 && EVP_marshal_private_key(&cbb, key.get()) == 1 &&
      CBB_finish(&cbb, &buf, &len) == 1) {
    priv_.assign(buf, buf + len);
    OPENSSL_free(buf);
  } else {
    CBB_cleanup(&cbb);
  }
}

int CertKey::pkey_type() const noexcept {
  return kind_ == CertKind::ec_p256 || kind_ == CertKind::ec_p384 ? EVP_PKEY_EC : EVP_PKEY_RSA;
}

std::vector<std::uint8_t> CertKey::build(std::string_view name, const Secrets& s, std::size_t pad) const {
  std::vector<std::uint8_t> der;
  auto key = load_private(priv_);
  bssl::UniquePtr<X509> x(X509_new());
  bssl::UniquePtr<X509_ALGOR> alg(X509_ALGOR_new());
  if (!key || !x || !alg) {
    return der;
  }
  const auto spki = spki_of(key.get());
  std::array<std::uint8_t, 16> serial{};
  crypto::random_bytes(serial);
  serial[0] &= 0x7f;
  serial[0] |= 0x01;
  bssl::UniquePtr<BIGNUM> bn(BN_bin2bn(serial.data(), serial.size(), nullptr));
  const int sig_nid = pkey_type() == EVP_PKEY_EC ? NID_ecdsa_with_SHA256 : NID_sha256WithRSAEncryption;
  X509_NAME* subject = X509_get_subject_name(x.get());
  if (spki.empty() || !bn ||
      X509_ALGOR_set0(alg.get(), OBJ_nid2obj(sig_nid), pkey_type() == EVP_PKEY_EC ? V_ASN1_UNDEF : V_ASN1_NULL,
                      nullptr) != 1 ||
      X509_set_version(x.get(), X509_VERSION_3) != 1 ||
      BN_to_ASN1_INTEGER(bn.get(), X509_get_serialNumber(x.get())) == nullptr ||
      X509_gmtime_adj(X509_getm_notBefore(x.get()), -86400) == nullptr ||
      X509_gmtime_adj(X509_getm_notAfter(x.get()), cert_days * 86400) == nullptr ||
      (!name.empty() &&
       X509_NAME_add_entry_by_NID(subject, NID_commonName, MBSTRING_ASC,
                                  reinterpret_cast<const unsigned char*>(name.data()),
                                  static_cast<ossl_ssize_t>(name.size()), -1, 0) != 1) ||
      X509_set_issuer_name(x.get(), subject) != 1 || X509_set_pubkey(x.get(), key.get()) != 1) {
    return der;
  }
  if (pad > 0) {
    std::vector<std::uint8_t> junk(pad);
    crypto::random_bytes(junk);
    bssl::UniquePtr<ASN1_OCTET_STRING> oct(ASN1_OCTET_STRING_new());
    if (!oct || ASN1_OCTET_STRING_set(oct.get(), junk.data(), static_cast<int>(junk.size())) != 1) {
      return der;
    }
    static constexpr std::uint8_t sct_oid[] = {0x06, 0x0a, 0x2b, 0x06, 0x01, 0x04, 0x01, 0xd6, 0x79, 0x02, 0x04, 0x02};
    const std::uint8_t* op = sct_oid;
    bssl::UniquePtr<ASN1_OBJECT> obj(d2i_ASN1_OBJECT(nullptr, &op, sizeof(sct_oid)));
    bssl::UniquePtr<X509_EXTENSION> ext(obj ? X509_EXTENSION_create_by_OBJ(nullptr, obj.get(), 0, oct.get())
                                            : nullptr);
    if (!ext || X509_add_ext(x.get(), ext.get(), -1) != 1) {
      return der;
    }
  }
  const auto mac = cert_mac(s, spki);
  if (X509_set1_signature_algo(x.get(), alg.get()) != 1 ||
      X509_set1_signature_value(x.get(), mac.data(), mac.size()) != 1) {
    return der;
  }
  std::uint8_t* buf = nullptr;
  const int len = i2d_X509(x.get(), &buf);
  if (len > 0 && buf != nullptr) {
    der.assign(buf, buf + len);
  }
  OPENSSL_free(buf);
  return der;
}

std::vector<std::uint8_t> CertKey::issue(std::string_view name, const Secrets& s, std::size_t target_size) const {
  auto der = build(name, s, 0);
  constexpr std::size_t overhead = 24;
  if (der.empty() || target_size <= der.size() + overhead) {
    return der;
  }
  std::size_t pad = target_size - der.size() - overhead;
  for (int i = 0; i < 3; ++i) {
    auto next = build(name, s, pad);
    if (next.empty()) {
      return der;
    }
    der = std::move(next);
    if (der.size() == target_size) {
      break;
    }
    const auto diff = static_cast<long>(target_size) - static_cast<long>(der.size());
    if (diff < 0 && static_cast<std::size_t>(-diff) >= pad) {
      break;
    }
    pad = static_cast<std::size_t>(static_cast<long>(pad) + diff);
  }
  return der;
}

bool verify_cert(std::span<const std::uint8_t> der, const Secrets& s) {
  const std::uint8_t* p = der.data();
  bssl::UniquePtr<X509> x(d2i_X509(nullptr, &p, static_cast<long>(der.size())));
  if (!x || p != der.data() + der.size()) {
    return false;
  }
  EVP_PKEY* key = X509_get0_pubkey(x.get());
  if (key == nullptr) {
    return false;
  }
  const auto spki = spki_of(key);
  const ASN1_BIT_STRING* sig = nullptr;
  const X509_ALGOR* alg = nullptr;
  X509_get0_signature(&sig, &alg, x.get());
  if (spki.empty() || sig == nullptr || ASN1_STRING_length(sig) != 64) {
    return false;
  }
  const auto mac = cert_mac(s, spki);
  return crypto::equal(std::span(ASN1_STRING_get0_data(sig), 64), mac);
}

std::size_t ReplayCache::Hash::operator()(const SessionIdBytes& b) const noexcept {
  std::size_t h = 0;
  std::memcpy(&h, b.data(), sizeof(h));
  return h;
}

bool ReplayCache::insert(const SessionIdBytes& id, std::chrono::steady_clock::time_point now) {
  while (!order_.empty() && (now - order_.front().at > window_ || order_.size() >= capacity_)) {
    seen_.erase(order_.front().id);
    order_.pop_front();
  }
  if (!seen_.insert(id).second) {
    return false;
  }
  order_.push_back(Entry{id, now});
  return true;
}

std::optional<ShortId> parse_short_id(std::string_view hex) {
  ShortId id{};
  auto bytes = hex_decode(hex);
  if (!bytes || bytes->size() > id.size()) {
    return std::nullopt;
  }
  std::copy(bytes->begin(), bytes->end(), id.begin());
  return id;
}

}
