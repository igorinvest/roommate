#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/wire/auth.hpp"
#include "server/policy/routing.hpp"
#include "server/sessions/stream_user.hpp"
#include "server/stats.hpp"

namespace roommate::server {

class AuthProvider;

// The users of the relay. They have no session: no address in the VPN and nothing to resume. What the server
// remembers of each is the services they may reach and the bytes they moved.
class RelayUsers {
public:
  struct User : StreamUser {
    unsigned connections = 0;
  };

  RelayUsers(AuthProvider& auth, const Routing& routing) : auth_(auth), routing_(routing) {}

  // Whom a Proxy-Authorization header names, if its password is right and the user is enabled; otherwise null. The
  // user stays valid as long as this object.
  User* sign_in(std::string_view header, const core::auth::RelayServerKey& server_key);
  // The sites a user may open, as JSON.
  std::string sites() const { return core::proto::relay_sites_json(routing_.relay_sites()); }
  bool active(const User& user) const;
  void catalog_changed();
  void add_traffic(std::vector<UserTraffic>& to) const;

private:
  AuthProvider& auth_;
  const Routing& routing_;
  std::map<std::string, std::unique_ptr<User>, std::less<>> users_;
};

}
