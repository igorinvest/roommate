#include "server/fronts/certificate_files.hpp"

namespace roommate::server {

bool load_certificate(SSL_CTX* ctx, const TlsFiles& files) {
  return SSL_CTX_use_certificate_chain_file(ctx, files.cert_file.c_str()) == 1 &&
         SSL_CTX_use_PrivateKey_file(ctx, files.key_file.c_str(), SSL_FILETYPE_PEM) == 1 &&
         SSL_CTX_check_private_key(ctx) == 1;
}

bool replace_certificate(SSL_CTX* ctx, const TlsFiles& files) {
  const bssl::UniquePtr<SSL_CTX> trial(SSL_CTX_new(TLS_method()));
  return trial && load_certificate(trial.get(), files) && load_certificate(ctx, files);
}

}
