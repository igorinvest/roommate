#pragma once

#include <optional>
#include <string>
#include <string_view>

typedef struct ssl_ctx_st SSL_CTX;
typedef struct x509_st X509;

namespace roommate::core {

// A certificate's fingerprint: SHA-256 of its public key, in base64url. A renewed certificate with
// the same key keeps it.
std::string certificate_pin(const X509* cert);
bool valid_pin(std::string_view pin);

// Connections of this context accept exactly the server certificate with this fingerprint, whoever
// issued it and whatever name and dates it has. TLS itself checks that the server holds its key.
bool accept_only(SSL_CTX* ctx, std::string_view pin);

// The name to send in the TLS hello: none for an IP address, which TLS does not allow there.
bool sendable_name(std::string_view name);

}
