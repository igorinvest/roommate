#include "client/profile/import_link.hpp"

#include <span>

#include "core/base/base64.hpp"

namespace roommate::client::import_link {

using core::Errc;
using core::fail;
namespace base64 = core::base64;

std::string make(std::string_view config) {
  const auto* p = reinterpret_cast<const std::uint8_t*>(config.data());
  return std::string(prefix) + base64::encode(std::span<const std::uint8_t>(p, config.size()), true);
}

Result<std::string> parse(std::string_view link) {
  while (!link.empty() && (link.back() == '\n' || link.back() == '\r' || link.back() == ' ')) {
    link.remove_suffix(1);
  }
  while (!link.empty() && link.front() == ' ') {
    link.remove_prefix(1);
  }
  if (!link.starts_with(prefix) || link.size() == prefix.size() || link.size() > 16384) {
    return fail(Errc::malformed);
  }
  auto bytes = base64::decode(link.substr(prefix.size()));
  if (!bytes) {
    return fail(Errc::malformed);
  }
  return std::string(bytes->begin(), bytes->end());
}

}
