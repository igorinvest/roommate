#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "tunnel_setup.hpp"

namespace roommate::service {

// One server: the profile and what goes with it, the user's choices and what the server last said it offers.
struct SavedServer {
  struct Offered {
    std::string id;
    std::string name;
    // On by the server's default. The user's choice is TunnelChoices::services.
    bool selected = false;

    bool operator==(const Offered&) const = default;
  };

  // Letters and digits.
  std::string id;
  std::string profile;
  app::TunnelChoices choices;
  std::vector<Offered> catalog;
  bool on = true;
  // It may carry the sites of a server that is down, when it has them too.
  bool takes_over = true;
};

struct Saved {
  // In the order that decides which one gets a site that several of them have.
  std::vector<SavedServer> servers;
  bool start_with_computer = false;
};

// Keeps it in one file that only root can read, because the profiles hold the user's secrets.
class ProfileStore {
public:
  explicit ProfileStore(std::filesystem::path path) : path_(std::move(path)) {}

  // Without the servers whose profile is damaged; empty when there is no file.
  Saved load() const;
  bool save(const Saved& all) const;
  bool remove() const;

  // Where the client keeps the servers' lists of sites.
  std::filesystem::path lists() const { return path_.parent_path() / "lists"; }

private:
  std::filesystem::path path_;
};

}
