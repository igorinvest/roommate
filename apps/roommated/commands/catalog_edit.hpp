#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "admin/json.hpp"
#include "config/config.hpp"
#include "config/ranges.hpp"
#include "core/wire/capsule.hpp"

namespace roommated {

struct CatalogAddition {
  // The whole catalog file with the new service at its end; the rest of it is unchanged.
  std::string text;
  CatalogFile::Service service;
};

// Adds a service to the text of a catalog. `addresses` is what an operator types, separated by commas or
// spaces: sites (a name or a link; the site and its subdomains), IPv4 addresses and ranges, and network
// numbers (AS64500). `list` names the community list it follows, whose sites replace the typed ones at each
// refresh; empty: none. The error is for people.
std::expected<CatalogAddition, std::string> add_service(std::string_view text, const std::filesystem::path& path,
                                                        std::string_view name, std::string_view addresses,
                                                        std::string_view list = {});

// The catalog's text without this service. Everything else in the file stays, comments too. The error is for people.
std::expected<std::string, std::string> remove_service(std::string_view text, const std::filesystem::path& path,
                                                       std::string_view id);

// What `catalog list` and `catalog add` say about a service. `saved`: what was downloaded for it, or null.
roommate::admin::ServiceDoc service_doc(const CatalogFile::Service& svc, const RangesEntry* saved);

// Clients get the whole catalog in one message, and close a QUIC connection that brings a longer one. Some
// room is left for the ranges of network numbers, which are downloaded later.
inline constexpr std::size_t max_client_size = roommate::core::capsule::max_capsule_value - 5 * 1024;
// How long that message is.
std::size_t client_size(CatalogFile file, const RangesFile& ranges);

// `roommated catalog add NAME ADDRESSES... [--list LIST]`: saves the service and tells the running server.
int catalog_add_command(const std::filesystem::path& config_path, std::string_view name, std::string_view addresses,
                        std::string_view list, bool as_json);

// `roommated catalog remove ID`: takes the service out and tells the running server.
int catalog_remove_command(const std::filesystem::path& config_path, std::string_view id, bool as_json);

}
