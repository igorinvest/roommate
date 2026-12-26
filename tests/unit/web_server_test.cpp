#include <gtest/gtest.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include "machine/certificate.hpp"
#include "machine/web_server.hpp"

using namespace roommated;

namespace {

std::pair<std::string, std::string> self_signed(const std::string& name) {
  bssl::UniquePtr<EVP_PKEY_CTX> kctx(EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr));
  EVP_PKEY_keygen_init(kctx.get());
  EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kctx.get(), NID_X9_62_prime256v1);
  EVP_PKEY* raw = nullptr;
  EVP_PKEY_keygen(kctx.get(), &raw);
  bssl::UniquePtr<EVP_PKEY> key(raw);
  bssl::UniquePtr<X509> cert(X509_new());
  X509_set_version(cert.get(), X509_VERSION_3);
  ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
  X509_gmtime_adj(X509_getm_notBefore(cert.get()), -60);
  X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600);
  X509_set_pubkey(cert.get(), key.get());
  const std::string san = "DNS:" + name;
  bssl::UniquePtr<X509_EXTENSION> ext(X509V3_EXT_nconf_nid(nullptr, nullptr, NID_subject_alt_name, san.c_str()));
  X509_add_ext(cert.get(), ext.get(), -1);
  X509_sign(cert.get(), key.get(), EVP_sha256());
  bssl::UniquePtr<BIO> cb(BIO_new(BIO_s_mem()));
  PEM_write_bio_X509(cb.get(), cert.get());
  bssl::UniquePtr<BIO> kb(BIO_new(BIO_s_mem()));
  PEM_write_bio_PrivateKey(kb.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr);
  const std::uint8_t* d = nullptr;
  std::size_t n = 0;
  BIO_mem_contents(cb.get(), &d, &n);
  std::string c(reinterpret_cast<const char*>(d), n);
  BIO_mem_contents(kb.get(), &d, &n);
  return {c, std::string(reinterpret_cast<const char*>(d), n)};
}

}

TEST(Certificate, CertificatePairMustMatchTheDomain) {
  const auto [cert, key] = self_signed("vpn.test");
  const auto other = self_signed("vpn.test");
  EXPECT_EQ(check_cert_pair(cert, key, "vpn.test"), "");
  EXPECT_EQ(check_cert_pair(cert, key, "other.test"), "the certificate is not for other.test");
  EXPECT_EQ(check_cert_pair(cert, other.second, "vpn.test"), "the key does not belong to the certificate");
  EXPECT_EQ(check_cert_pair("junk", key, "vpn.test"), "the certificate file has no PEM certificate");
}

TEST(WebServer, FindsTheSiteCertificate) {
  const std::map<std::filesystem::path, std::string> files = {
      {"/etc/nginx/sites-enabled/site",
       "server {\n    listen 443 ssl;\n    server_name site.test;\n    ssl_certificate /etc/ssl/site.crt;\n"
       "    ssl_certificate_key keys/site.key;\n}\n"}};
  const auto c = nginx_site_cert(files, "/etc/nginx", "site.test");
  ASSERT_TRUE(c);
  EXPECT_EQ(c->cert, "/etc/ssl/site.crt");
  EXPECT_EQ(c->key, "/etc/nginx/keys/site.key");
  EXPECT_FALSE(nginx_site_cert(files, "/etc/nginx", "other.test"));
}

TEST(WebServer, SitesAreTheFirstNameOfEachHttpsServer) {
  const std::map<std::filesystem::path, std::string> files = {
      {"/etc/nginx/a",
       "server { listen 80; server_name plain.test; }\nserver { listen 443 ssl; server_name a.test www.a.test; }\n"
       "server { listen 127.0.0.1:8443 ssl; server_name local.test; }\nserver { listen [::]:443 ssl; server_name "
       "b.test; }\n"}};
  EXPECT_EQ(nginx_sites(files, 443), (std::vector<std::string>{"a.test", "b.test"}));
}

TEST(WebServer, LinesPassTheHiddenPathToWhereRoommateListens) {
  EXPECT_NE(nginx_lines("/p", "unix:/run/x.sock").find("location = /p {\n    proxy_pass http://unix:/run/x.sock:;"),
            std::string::npos);
  EXPECT_NE(nginx_lines("/p", "127.0.0.1:8080").find("proxy_pass http://127.0.0.1:8080;"), std::string::npos);
  EXPECT_NE(caddy_lines("a.test", "/p", "unix:/run/x.sock").find("reverse_proxy unix//run/x.sock {"),
            std::string::npos);
  // Debian 13 has Caddy 2.6, which refuses the whole file for an option it does not know.
  EXPECT_EQ(caddy_lines("a.test", "/p", "unix:/run/x.sock").find("stream_timeout"), std::string::npos);
  EXPECT_NE(caddy_lines("a.test", "/p", "127.0.0.1:8080").find("reverse_proxy 127.0.0.1:8080 {"), std::string::npos);
}
