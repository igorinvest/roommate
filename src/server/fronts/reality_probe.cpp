#include "server/fronts/reality_probe.hpp"

#include <cerrno>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pool.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "core/reality/fingerprint.hpp"

namespace roommate::server {

namespace {

using Clock = std::chrono::steady_clock;

class Fd {
public:
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  int get() const noexcept { return fd_; }

private:
  int fd_;
};

int remaining_ms(Clock::time_point deadline) {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
  return left > 0 ? static_cast<int>(left) : 0;
}

bool wait_fd(int fd, short events, Clock::time_point deadline) {
  pollfd p{fd, events, 0};
  for (;;) {
    const int ms = remaining_ms(deadline);
    if (ms == 0) {
      return false;
    }
    const int r = ::poll(&p, 1, ms);
    if (r > 0) {
      return true;
    }
    if (r < 0 && errno != EINTR) {
      return false;
    }
  }
}

CertificateKey classify(EVP_PKEY* key) {
  if (key == nullptr) {
    return CertificateKey::unknown;
  }
  const int bits = EVP_PKEY_bits(key);
  switch (EVP_PKEY_id(key)) {
    case EVP_PKEY_EC:
      return bits > 256 ? CertificateKey::ec_p384 : CertificateKey::ec_p256;
    case EVP_PKEY_RSA:
      return bits > 3072 ? CertificateKey::rsa4096 : bits > 2048 ? CertificateKey::rsa3072 : CertificateKey::rsa2048;
    case EVP_PKEY_ED25519:
      return CertificateKey::ed25519;
    default:
      return CertificateKey::unknown;
  }
}

}

core::Result<TargetProfile> probe_target(const std::string& host, std::uint16_t port, const std::string& sni,
                                         std::chrono::milliseconds timeout) {
  TargetProfile out;
  const auto start = Clock::now();
  const auto deadline = start + timeout;
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const auto port_s = std::to_string(port);
  if (::getaddrinfo(host.c_str(), port_s.c_str(), &hints, &res) != 0 || res == nullptr) {
    return core::fail(core::Errc::io);
  }
  for (addrinfo* a = res; a != nullptr; a = a->ai_next) {
    char buf[INET6_ADDRSTRLEN] = {};
    const void* src = a->ai_family == AF_INET
                          ? static_cast<const void*>(&reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr)
                          : static_cast<const void*>(&reinterpret_cast<sockaddr_in6*>(a->ai_addr)->sin6_addr);
    if (::inet_ntop(a->ai_family, src, buf, sizeof(buf)) != nullptr) {
      out.addresses.emplace_back(buf);
    }
  }
  Fd fd(::socket(res->ai_family, SOCK_STREAM, 0));
  if (fd.get() < 0) {
    ::freeaddrinfo(res);
    return core::fail(core::Errc::socket);
  }
  ::fcntl(fd.get(), F_SETFL, ::fcntl(fd.get(), F_GETFL) | O_NONBLOCK);
  const int rc = ::connect(fd.get(), res->ai_addr, res->ai_addrlen);
  ::freeaddrinfo(res);
  if (rc != 0 && errno != EINPROGRESS) {
    return core::fail(core::Errc::io);
  }
  if (rc != 0) {
    int err = 0;
    socklen_t len = sizeof(err);
    if (!wait_fd(fd.get(), POLLOUT, deadline) || ::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &err, &len) != 0 ||
        err != 0) {
      return core::fail(core::Errc::io);
    }
  }
  const auto connected = Clock::now();
  out.connect_ms =
      static_cast<unsigned>(std::chrono::duration_cast<std::chrono::milliseconds>(connected - start).count());

  bssl::UniquePtr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()));
  if (!ctx || !core::fingerprint::configure_ctx(ctx.get(), core::fingerprint::HelloProfile::chrome)) {
    return core::fail(core::Errc::tls);
  }
  SSL_CTX_set_default_verify_paths(ctx.get());
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_NONE, nullptr);
  bssl::UniquePtr<SSL> ssl(SSL_new(ctx.get()));
  if (!ssl || !core::fingerprint::configure_ssl(ssl.get(), core::fingerprint::HelloProfile::chrome) ||
      (!sni.empty() && (SSL_set_tlsext_host_name(ssl.get(), sni.c_str()) != 1 ||
                        X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl.get()), sni.c_str(), sni.size()) != 1)) ||
      SSL_set_fd(ssl.get(), fd.get()) != 1) {
    return core::fail(core::Errc::tls);
  }
  for (;;) {
    const int r = SSL_connect(ssl.get());
    if (r == 1) {
      break;
    }
    const int e = SSL_get_error(ssl.get(), r);
    if ((e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) ||
        !wait_fd(fd.get(), e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, deadline)) {
      return core::fail(core::Errc::tls);
    }
  }
  out.handshake_ms =
      static_cast<unsigned>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - connected).count());
  out.version = static_cast<std::uint16_t>(SSL_version(ssl.get()));
  out.group = SSL_get_group_id(ssl.get());
  if (const SSL_CIPHER* c = SSL_get_current_cipher(ssl.get())) {
    out.cipher = SSL_CIPHER_get_protocol_id(c);
  }
  const std::uint8_t* alpn = nullptr;
  unsigned alpn_len = 0;
  SSL_get0_alpn_selected(ssl.get(), &alpn, &alpn_len);
  out.alpn.assign(reinterpret_cast<const char*>(alpn), alpn_len);
  out.verified = SSL_get_verify_result(ssl.get()) == X509_V_OK;
  if (const STACK_OF(CRYPTO_BUFFER)* chain = SSL_get0_peer_certificates(ssl.get())) {
    out.chain_count = sk_CRYPTO_BUFFER_num(chain);
    for (std::size_t i = 0; i < out.chain_count; ++i) {
      out.chain_bytes += CRYPTO_BUFFER_len(sk_CRYPTO_BUFFER_value(chain, i));
    }
    if (out.chain_count > 0) {
      const CRYPTO_BUFFER* leaf = sk_CRYPTO_BUFFER_value(chain, 0);
      const std::uint8_t* p = CRYPTO_BUFFER_data(leaf);
      bssl::UniquePtr<X509> x(d2i_X509(nullptr, &p, static_cast<long>(CRYPTO_BUFFER_len(leaf))));
      if (x) {
        out.key = classify(X509_get0_pubkey(x.get()));
        bssl::UniquePtr<GENERAL_NAMES> names(
            static_cast<GENERAL_NAMES*>(X509_get_ext_d2i(x.get(), NID_subject_alt_name, nullptr, nullptr)));
        for (std::size_t i = 0; names && i < sk_GENERAL_NAME_num(names.get()); ++i) {
          if (const auto* n = sk_GENERAL_NAME_value(names.get(), i); n->type == GEN_DNS) {
            out.names.emplace_back(reinterpret_cast<const char*>(ASN1_STRING_get0_data(n->d.dNSName)),
                                   static_cast<std::size_t>(ASN1_STRING_length(n->d.dNSName)));
          }
        }
      }
    }
  }
  SSL_shutdown(ssl.get());
  return out;
}

}
