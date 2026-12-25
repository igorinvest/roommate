#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace roommate::core {

std::string ascii_lower(std::string_view s);
std::string_view trim(std::string_view s);
std::string hex_encode(std::span<const std::uint8_t> bytes);
std::optional<std::vector<std::uint8_t>> hex_decode(std::string_view hex);
std::optional<std::uint16_t> parse_port(std::string_view s);
std::optional<std::pair<std::string, std::uint16_t>> split_host_port(std::string_view s);
bool valid_host_name(std::string_view host);
bool valid_url_path(std::string_view path);
std::string normalize_domain(std::string_view name);

}
