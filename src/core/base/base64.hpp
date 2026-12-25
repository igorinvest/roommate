#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/base/errc.hpp"

namespace roommate::core::base64 {

std::string encode(std::span<const std::uint8_t> in, bool url = false);

Result<std::vector<std::uint8_t>> decode(std::string_view in);

}
