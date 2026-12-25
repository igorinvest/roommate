#pragma once

#include <cstdint>

typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;

namespace roommate::core::fingerprint {

// What Chrome sends when it opens a page (HTTP/2), and when a page opens a WebSocket.
enum class HelloProfile : std::uint8_t { chrome, chrome_websocket };

bool configure_ctx(SSL_CTX* ctx, HelloProfile p);
bool configure_ssl(SSL* ssl, HelloProfile p);

}
