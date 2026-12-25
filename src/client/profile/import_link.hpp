#pragma once

#include <string>
#include <string_view>

#include "core/base/errc.hpp"

// The roommate://import/ link: a client profile in one line, to send to a user.
namespace roommate::client::import_link {

using core::Result;

inline constexpr std::string_view prefix = "roommate://import/";

std::string make(std::string_view config);
Result<std::string> parse(std::string_view link);

}
