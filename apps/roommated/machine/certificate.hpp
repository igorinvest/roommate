#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>

#include "admin/json.hpp"
#include "app_error.hpp"
#include "config/config.hpp"

namespace roommated {

// Makes the certificate Roommate uses when it is given none: one PEM file with the key and a
// self-signed certificate. A file that is there already is kept, so links stay valid. When root makes
// it, it belongs to the owner of its directory, the account the server runs as.
std::optional<AppError> make_own_certificate(const std::filesystem::path& file, const std::string& name);

// The fingerprint links must carry for this certificate file, or empty when a public authority vouches
// for it and clients can check it like a browser does. Dates do not matter here.
std::expected<std::string, AppError> pin_for(const std::filesystem::path& cert_file);

// Where a website's certificate may be on this machine.
struct WebsiteSources {
  std::filesystem::path letsencrypt = "/etc/letsencrypt/live";
  std::filesystem::path caddy = "/var/lib/caddy/.local/share/caddy/certificates";
  bool nginx = true;
};

struct WebsiteCertificate {
  std::string source{};  // "nginx", "Caddy" or "Let's Encrypt"
  std::filesystem::path file;
  std::string pem;  // the chain, then the key
};

// The certificate the web server on this machine uses for the domain: from nginx's configuration, Caddy's
// storage or Let's Encrypt; the one that lasts longest if there are several.
std::optional<WebsiteCertificate> find_website_certificate(const std::string& domain, const WebsiteSources& from = {});

// What WebSocket and QUIC use with this configuration, for people. Changes nothing.
roommate::admin::CertificateDoc describe_certificate(const DaemonConfig& cfg, const WebsiteSources& from = {});

// Copies it to where the server's account can read it (DaemonConfig::website_certificate). Sets *changed when the
// copy is new. An error when there is none.
std::optional<AppError> copy_website_certificate(const DaemonConfig& cfg, bool* changed = nullptr,
                                                 const WebsiteSources& from = {});

// What is wrong with a certificate and key for a website, or an empty string.
std::string check_cert_pair(const std::string& cert_pem, const std::string& key_pem, const std::string& domain);

// What is wrong with a certificate and key sent as one PEM text, or an empty string.
std::string check_uploaded(const std::string& pem);
// Writes a PEM file with a key, readable only by the owner of its directory.
std::optional<AppError> store_certificate(const std::filesystem::path& file, const std::string& pem);

// The same for a file that must never change once it is there: an existing one is kept.
std::optional<AppError> store_once(const std::filesystem::path& file, const std::string& text);

// `roommated certificate`: brings the copy up to date, and has the running server take a new one. The
// service runs it when it starts, and a timer runs it daily, because web servers renew certificates.
int certificate_command(const std::filesystem::path& config_path);

// Fills in the fingerprints of the certificates this configuration uses (websocket_pin and
// server.quic->pin), making Roommate's own certificate first when it is needed.
std::optional<AppError> prepare_certificates(DaemonConfig& cfg);

}
