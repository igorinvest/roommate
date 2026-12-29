#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "client/profile/profile.hpp"
#include "client/servers/several_servers.hpp"
#include "core/wire/proto.hpp"

// For apps that use several servers at once.

namespace roommate::app {

// The lists of sites the servers told about, one file each, so that the client knows which sites are a server's while
// that one cannot be reached. A server is named by what the app calls it: letters, digits and "-".
class KeptLists {
public:
  // Empty: nothing is kept.
  explicit KeptLists(std::filesystem::path folder) : folder_(std::move(folder)) {}

  static bool is_name(std::string_view server);

  std::optional<core::proto::CatalogReply> read(const std::string& server) const;
  void write(const std::string& server, const core::proto::CatalogReply& list) const;
  void forget(const std::string& server) const;
  // Removes those of servers that are not among these.
  void forget_others(const std::vector<std::string>& servers) const;

private:
  std::filesystem::path file(const std::string& server) const;

  std::filesystem::path folder_;
};

// What the client needs for one of several servers, from its profile with the user's choices in it (apply_choices).
client::ServerSetup server_setup(const client::Profile& profile, bool takes_over,
                                 std::optional<core::proto::CatalogReply> list);

}
