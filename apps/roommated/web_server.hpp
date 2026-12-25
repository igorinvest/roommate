#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace roommated {

// Roommate reads the web server's configuration on this machine and never changes it.

// The files in the output of `nginx -T`.
std::map<std::filesystem::path, std::string> split_nginx_dump(const std::string& dump);

struct CertFiles {
  std::filesystem::path cert;
  std::filesystem::path key;
};
// The certificate of the HTTPS site `name` that nginx serves on `port`.
std::optional<CertFiles> nginx_site_cert(const std::map<std::filesystem::path, std::string>& files,
                                         const std::filesystem::path& conf_dir, const std::string& name,
                                         std::uint16_t port = 443);

// The first name of every HTTPS site nginx serves on `port`.
std::vector<std::string> nginx_sites(const std::map<std::filesystem::path, std::string>& files, std::uint16_t port);

// What the operator adds to their site so it passes the hidden path to Roommate. `at` is
// websocket.listen: unix:/path or address:port.
std::string nginx_lines(const std::string& path, const std::string& at);
std::string caddy_lines(const std::string& domain, const std::string& path, const std::string& at);

}
