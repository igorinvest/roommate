#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "config/config.hpp"

namespace roommated {

struct CatalogAddition {
  // The whole catalog file with the new service at its end; the rest of it is unchanged.
  std::string text;
  CatalogFile::Service service;
};

// Adds a service to the text of a catalog. `addresses` is what an operator types, separated by commas or
// spaces: sites (a name or a link; the site and its subdomains), IPv4 addresses and ranges, and network
// numbers (AS64500). The error is for people.
std::expected<CatalogAddition, std::string> add_service(std::string_view text, const std::filesystem::path& path,
                                                        std::string_view name, std::string_view addresses);

// `roommated catalog add NAME ADDRESSES...`: saves the service and tells the running server.
int catalog_add_command(const std::filesystem::path& config_path, std::string_view name, std::string_view addresses,
                        bool as_json);

}
