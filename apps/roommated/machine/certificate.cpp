#include "machine/certificate.hpp"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/ec_key.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/nid.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "core/base/crypto.hpp"
#include "core/base/pin.hpp"
#include "exit_codes.hpp"
#include "fs.hpp"
#include "machine/web_server.hpp"
#include "proc.hpp"
#include "service/control.hpp"

namespace roommated {

namespace {

constexpr long lifetime_s = 3650L * 86400;

std::string self_signed(const std::string& name) {
  bssl::UniquePtr<EC_KEY> ec(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1));
  bssl::UniquePtr<EVP_PKEY> key(EVP_PKEY_new());
  bssl::UniquePtr<X509> x(X509_new());
  bssl::UniquePtr<BIO> out(BIO_new(BIO_s_mem()));
  std::array<std::uint8_t, 16> serial{};
  roommate::core::crypto::random_bytes(serial);
  serial[0] = static_cast<std::uint8_t>((serial[0] & 0x7f) | 0x01);
  bssl::UniquePtr<BIGNUM> number(BN_bin2bn(serial.data(), serial.size(), nullptr));
  if (!ec || !key || !x || !out || !number || EC_KEY_generate_key(ec.get()) != 1 ||
      EVP_PKEY_set1_EC_KEY(key.get(), ec.get()) != 1) {
    return {};
  }
  X509_NAME* subject = X509_get_subject_name(x.get());
  if (X509_set_version(x.get(), X509_VERSION_3) != 1 ||
      BN_to_ASN1_INTEGER(number.get(), X509_get_serialNumber(x.get())) == nullptr ||
      X509_gmtime_adj(X509_getm_notBefore(x.get()), -86400) == nullptr ||
      X509_gmtime_adj(X509_getm_notAfter(x.get()), lifetime_s) == nullptr ||
      X509_NAME_add_entry_by_NID(subject, NID_commonName, MBSTRING_UTF8,
                                 reinterpret_cast<const unsigned char*>(name.data()),
                                 static_cast<ossl_ssize_t>(name.size()), -1, 0) != 1 ||
      X509_set_issuer_name(x.get(), subject) != 1 || X509_set_pubkey(x.get(), key.get()) != 1) {
    return {};
  }
  const std::string names = "DNS:" + name;
  bssl::UniquePtr<X509_EXTENSION> san(X509V3_EXT_nconf_nid(nullptr, nullptr, NID_subject_alt_name, names.c_str()));
  if (!san || X509_add_ext(x.get(), san.get(), -1) != 1 || X509_sign(x.get(), key.get(), EVP_sha256()) == 0 ||
      PEM_write_bio_PrivateKey(out.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
      PEM_write_bio_X509(out.get(), x.get()) != 1) {
    return {};
  }
  const std::uint8_t* data = nullptr;
  std::size_t len = 0;
  if (BIO_mem_contents(out.get(), &data, &len) != 1) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(data), len);
}

bool publicly_trusted(X509* leaf, STACK_OF(X509) * chain) {
  bssl::UniquePtr<X509_STORE> store(X509_STORE_new());
  bssl::UniquePtr<X509_STORE_CTX> ctx(X509_STORE_CTX_new());
  bool ok = store && ctx && X509_STORE_set_default_paths(store.get()) == 1 &&
            X509_STORE_CTX_init(ctx.get(), store.get(), leaf, chain) == 1;
  if (ok) {
    X509_STORE_CTX_set_flags(ctx.get(), X509_V_FLAG_NO_CHECK_TIME);
    ok = X509_verify_cert(ctx.get()) == 1;
  }
  ERR_clear_error();
  return ok;
}

}

std::optional<AppError> make_own_certificate(const std::filesystem::path& file, const std::string& name) {
  std::error_code ec;
  if (std::filesystem::exists(file, ec)) {
    return std::nullopt;
  }
  const auto cannot = [&](const std::string& why) {
    return AppError{file.string(), "", "cannot make the server's certificate: " + why};
  };
  const auto pem = self_signed(name.empty() || name.size() > 64 ? "localhost" : name);
  if (pem.empty()) {
    return cannot("the TLS library failed");
  }
  return store_once(file, pem);
}

std::optional<AppError> store_once(const std::filesystem::path& file, const std::string& text) {
  // Written under a name of its own and then linked, which fails when the file is there: a command
  // and the starting server may both get here, and they must end up with the same file.
  const auto fresh = file.string() + "." + std::to_string(::getpid());
  if (auto problem = store_certificate(fresh, text)) {
    return problem;
  }
  const int linked = ::link(fresh.c_str(), file.c_str());
  const int why = errno;
  ::unlink(fresh.c_str());
  if (linked != 0 && why != EEXIST) {
    return AppError{file.string(), "", std::string("cannot write: ") + std::strerror(why)};
  }
  return std::nullopt;
}

std::expected<std::string, AppError> pin_for(const std::filesystem::path& cert_file) {
  const auto pem = roommate::app::read_file(cert_file);
  if (!pem) {
    return std::unexpected(AppError{cert_file.string(), "", "cannot read the certificate"});
  }
  bssl::UniquePtr<BIO> in(BIO_new_mem_buf(pem->data(), static_cast<ossl_ssize_t>(pem->size())));
  bssl::UniquePtr<X509> leaf(PEM_read_bio_X509(in.get(), nullptr, nullptr, nullptr));
  if (!leaf) {
    ERR_clear_error();
    return std::unexpected(AppError{cert_file.string(), "", "has no PEM certificate"});
  }
  bssl::UniquePtr<STACK_OF(X509)> chain(sk_X509_new_null());
  while (X509* next = PEM_read_bio_X509(in.get(), nullptr, nullptr, nullptr)) {
    bssl::PushToStack(chain.get(), bssl::UniquePtr<X509>(next));
  }
  ERR_clear_error();
  return publicly_trusted(leaf.get(), chain.get()) ? std::string() : roommate::core::certificate_pin(leaf.get());
}

std::optional<AppError> store_certificate(const std::filesystem::path& file, const std::string& pem) {
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  struct stat dir{};
  if (::stat(file.parent_path().c_str(), &dir) != 0 ||
      !roommate::app::write_file_atomic(file, pem, 0600, dir.st_uid, dir.st_gid)) {
    return AppError{file.string(), "", std::string("cannot write the certificate: ") + std::strerror(errno)};
  }
  return std::nullopt;
}

std::string check_cert_pair(const std::string& cert_pem, const std::string& key_pem, const std::string& domain) {
  bssl::UniquePtr<BIO> cb(BIO_new_mem_buf(cert_pem.data(), static_cast<ossl_ssize_t>(cert_pem.size())));
  bssl::UniquePtr<X509> cert(PEM_read_bio_X509(cb.get(), nullptr, nullptr, nullptr));
  if (!cert) {
    return "the certificate file has no PEM certificate";
  }
  bssl::UniquePtr<BIO> kb(BIO_new_mem_buf(key_pem.data(), static_cast<ossl_ssize_t>(key_pem.size())));
  bssl::UniquePtr<EVP_PKEY> key(PEM_read_bio_PrivateKey(kb.get(), nullptr, nullptr, nullptr));
  if (!key) {
    return "the key file has no PEM private key";
  }
  if (X509_check_private_key(cert.get(), key.get()) != 1) {
    return "the key does not belong to the certificate";
  }
  if (X509_check_host(cert.get(), domain.data(), domain.size(), 0, nullptr) != 1) {
    return "the certificate is not for " + domain;
  }
  if (X509_cmp_current_time(X509_get0_notAfter(cert.get())) <= 0) {
    return "the certificate has expired";
  }
  if (X509_cmp_current_time(X509_get0_notBefore(cert.get())) > 0) {
    return "the certificate is not valid yet";
  }
  return {};
}

std::string check_uploaded(const std::string& pem) {
  bssl::UniquePtr<BIO> cert_in(BIO_new_mem_buf(pem.data(), static_cast<ossl_ssize_t>(pem.size())));
  bssl::UniquePtr<BIO> key_in(BIO_new_mem_buf(pem.data(), static_cast<ossl_ssize_t>(pem.size())));
  bssl::UniquePtr<X509> cert(PEM_read_bio_X509(cert_in.get(), nullptr, nullptr, nullptr));
  // An empty password: a key file with one must not make the TLS library ask for it.
  char none[] = "";
  bssl::UniquePtr<EVP_PKEY> key(PEM_read_bio_PrivateKey(key_in.get(), nullptr, nullptr, none));
  ERR_clear_error();
  if (!cert) {
    return "there is no certificate in PEM form";
  }
  if (!key) {
    return "there is no private key in PEM form, or it has a password";
  }
  if (X509_check_private_key(cert.get(), key.get()) != 1) {
    ERR_clear_error();
    return "the key does not belong to the certificate";
  }
  return {};
}

std::optional<WebsiteCertificate> find_website_certificate(const std::string& domain, const WebsiteSources& from) {
  std::vector<std::pair<std::string, CertFiles>> files;
  std::error_code ec;
  for (const auto& d : std::filesystem::directory_iterator(from.letsencrypt, ec)) {
    files.push_back({"Let's Encrypt", {d.path() / "fullchain.pem", d.path() / "privkey.pem"}});
  }
  // One directory per issuer, and in it one per name.
  for (const auto& issuer : std::filesystem::directory_iterator(from.caddy, ec)) {
    std::error_code inner;
    for (const auto& d : std::filesystem::directory_iterator(issuer.path(), inner)) {
      const auto name = d.path().filename().string();
      files.push_back({"Caddy", {d.path() / (name + ".crt"), d.path() / (name + ".key")}});
    }
  }
  if (from.nginx) {
    if (const auto dump = roommate::app::capture({"nginx", "-T"})) {
      const auto conf = split_nginx_dump(*dump);
      for (const std::uint16_t port : {std::uint16_t{443}, std::uint16_t{8443}}) {
        if (auto c = nginx_site_cert(conf, "/etc/nginx", domain, port)) {
          files.push_back({"nginx", *c});
        }
      }
    }
  }
  std::optional<WebsiteCertificate> best;
  std::int64_t best_end = 0;
  for (const auto& [source, f] : files) {
    const auto cert = roommate::app::read_file(f.cert);
    const auto key = roommate::app::read_file(f.key);
    if (!cert || !key || !check_cert_pair(*cert, *key, domain).empty()) {
      continue;
    }
    bssl::UniquePtr<BIO> in(BIO_new_mem_buf(cert->data(), static_cast<ossl_ssize_t>(cert->size())));
    bssl::UniquePtr<X509> x(PEM_read_bio_X509(in.get(), nullptr, nullptr, nullptr));
    std::int64_t end = 0;
    if (!x || ASN1_TIME_to_posix(X509_get0_notAfter(x.get()), &end) != 1 || (best && end <= best_end)) {
      continue;
    }
    best = WebsiteCertificate{source, f.cert, *cert + "\n" + *key};
    best_end = end;
  }
  ERR_clear_error();
  return best;
}

roommate::admin::CertificateDoc describe_certificate(const DaemonConfig& cfg, const WebsiteSources& from) {
  roommate::admin::CertificateDoc out;
  std::string pem;
  std::error_code ec;
  if (const auto& tls = cfg.server.websocket->tls) {
    out.file = tls->cert_file;
    out.source = tls->cert_file == cfg.own_certificate ? "Roommate" : "file";
    if (out.source == "Roommate" && !std::filesystem::exists(out.file, ec)) {
      return {.problem = "Roommate makes it when the server starts or a user's link is made."};
    }
    const auto text = roommate::app::read_file(out.file);
    if (!text) {
      return {.problem = "The file " + out.file + " cannot be read."};
    }
    pem = *text;
  } else if (cfg.domain.empty()) {
    return {.problem = "Set the domain first: your web server's certificate is found by it."};
  } else if (const auto found = find_website_certificate(cfg.domain, from)) {
    out.file = found->file.string();
    out.source = found->source;
    pem = found->pem;
  } else {
    return {.problem = "No valid certificate for " + cfg.domain + " was found in nginx, Caddy (" + from.caddy.string() +
                       ") or Let's Encrypt (" + from.letsencrypt.string() + ")."};
  }
  bssl::UniquePtr<BIO> in(BIO_new_mem_buf(pem.data(), static_cast<ossl_ssize_t>(pem.size())));
  bssl::UniquePtr<X509> leaf(PEM_read_bio_X509(in.get(), nullptr, nullptr, nullptr));
  if (!leaf) {
    ERR_clear_error();
    return {.problem = "The file " + out.file + " has no certificate in PEM form."};
  }
  (void)ASN1_TIME_to_posix(X509_get0_notAfter(leaf.get()), &out.until);
  bssl::UniquePtr<GENERAL_NAMES> names(
      static_cast<GENERAL_NAMES*>(X509_get_ext_d2i(leaf.get(), NID_subject_alt_name, nullptr, nullptr)));
  for (std::size_t i = 0; names && i < sk_GENERAL_NAME_num(names.get()); ++i) {
    if (const auto* n = sk_GENERAL_NAME_value(names.get(), i); n->type == GEN_DNS) {
      out.names.emplace_back(reinterpret_cast<const char*>(ASN1_STRING_get0_data(n->d.dNSName)),
                             static_cast<std::size_t>(ASN1_STRING_length(n->d.dNSName)));
    }
  }
  const auto pin = pin_for(out.file);
  out.trusted = pin && pin->empty();
  return out;
}

std::optional<AppError> copy_website_certificate(const DaemonConfig& cfg, bool* changed, const WebsiteSources& from) {
  if (cfg.domain.empty()) {
    return AppError{"", "websocket.domain",
                    "required for QUIC and the relay: they use your website's certificate, found by this name"};
  }
  const auto found = find_website_certificate(cfg.domain, from);
  if (!found) {
    return AppError{"", cfg.server.quic ? "quic.enabled" : "relay.enabled",
                    "found no valid certificate for " + cfg.domain +
                        " in nginx, Caddy or Let's Encrypt on this server, and " +
                        (cfg.server.quic ? "QUIC" : "the relay") + " needs the one your website uses"};
  }
  const auto to = cfg.website_certificate();
  if (roommate::app::read_file(to) == found->pem) {
    return std::nullopt;
  }
  if (auto problem = store_certificate(to, found->pem)) {
    return problem;
  }
  if (changed != nullptr) {
    *changed = true;
  }
  return std::nullopt;
}

int certificate_command(const std::filesystem::path& config_path) {
  auto cfg = load_config(config_path);
  if (!cfg) {
    roommate::app::report(cfg.error());
    return roommate::app::exit_config;
  }
  if (!uses_website_certificate(*cfg)) {
    return roommate::app::exit_ok;
  }
  bool changed = false;
  if (auto problem = copy_website_certificate(*cfg, &changed)) {
    roommate::app::report(*problem);
    // The service runs this before it starts. Without a certificate only the relay stays off.
    return cfg->server.quic ? roommate::app::exit_runtime : roommate::app::exit_ok;
  }
  std::error_code ec;
  if (changed && std::filesystem::exists(cfg->control, ec)) {
    const auto applied = apply_change(cfg->control, "all");
    std::fprintf(stderr, "copied the website's certificate; %s\n", applied.text.c_str());
    return applied.ok ? roommate::app::exit_ok : roommate::app::exit_runtime;
  }
  return roommate::app::exit_ok;
}

std::optional<AppError> prepare_certificates(DaemonConfig& cfg) {
  const auto pin = [&](const std::string& file, std::string& into) -> std::optional<AppError> {
    if (file == cfg.own_certificate) {
      if (auto problem = make_own_certificate(file, cfg.domain)) {
        return problem;
      }
    }
    auto p = pin_for(file);
    if (!p) {
      return p.error();
    }
    into = std::move(*p);
    return std::nullopt;
  };
  auto& s = cfg.server;
  if (s.websocket && s.websocket->tls) {
    if (auto problem = pin(s.websocket->tls->cert_file, cfg.websocket_pin)) {
      return problem;
    }
  }
  return s.quic ? pin(s.quic->cert_file, s.quic->pin) : std::nullopt;
}

}
