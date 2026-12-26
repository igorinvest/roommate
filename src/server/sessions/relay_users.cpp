#include "server/sessions/relay_users.hpp"

#include <algorithm>

#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "server/platform.hpp"

namespace roommate::server {

RelayUsers::User* RelayUsers::sign_in(std::string_view header, const core::auth::RelayServerKey& server_key) {
  constexpr std::string_view scheme = "basic ";
  if (header.size() <= scheme.size() || core::ascii_lower(header.substr(0, scheme.size())) != scheme) {
    return nullptr;
  }
  const auto decoded = core::base64::decode(core::trim(header.substr(scheme.size())));
  if (!decoded) {
    return nullptr;
  }
  const std::string pair(decoded->begin(), decoded->end());
  const auto colon = pair.find(':');
  if (colon == std::string::npos) {
    return nullptr;
  }
  const auto token = std::string_view(pair).substr(0, colon);
  const auto password = std::string_view(pair).substr(colon + 1);
  const auto record = core::auth::valid_token_format(token) ? auth_.lookup(token) : std::nullopt;
  if (!record || !record->enabled ||
      !core::crypto::equal(core::crypto::bytes(password),
                           core::crypto::bytes(core::auth::relay_password(record->secret, server_key)))) {
    return nullptr;
  }
  auto& user = users_[record->user_id];
  if (!user) {
    user = std::make_unique<User>();
    user->user_id = record->user_id;
    routing_.choose(user->selection, {});
  }
  return user.get();
}

bool RelayUsers::active(const User& user) const { return auth_.active(user.user_id); }

void RelayUsers::catalog_changed() {
  for (auto& [id, user] : users_) {
    routing_.update(user->selection);
  }
}

void RelayUsers::add_traffic(std::vector<UserTraffic>& to) const {
  for (const auto& [id, user] : users_) {
    auto at = std::ranges::lower_bound(to, id, {}, &UserTraffic::user_id);
    if (at == to.end() || at->user_id != id) {
      at = to.insert(at, UserTraffic{.user_id = id});
    }
    at->up += user->stream_up;
    at->down += user->stream_down;
    // However many connections a browser opens, it is one device.
    at->connected += user->connections > 0 ? 1 : 0;
  }
}

}
