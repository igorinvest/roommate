#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace roommated {

// The body of an https:// page. `ca`: a file of authorities to trust; empty: the system's.
std::optional<std::string> https_get(const std::string& url, const std::filesystem::path& ca, std::string& error);

}
