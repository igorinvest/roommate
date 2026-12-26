#pragma once

#include <openssl/ssl.h>

#include "server/settings.hpp"

namespace roommate::server {

// Reads the chain and the key into `ctx`. False: they cannot be read or do not belong together.
bool load_certificate(SSL_CTX* ctx, const TlsFiles& files);
// The same for a context in use, which keeps what it has when the new files are no good.
bool replace_certificate(SSL_CTX* ctx, const TlsFiles& files);

}
