#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "tunnel_setup.hpp"

namespace roommate::service {

// The profile and what goes with it: the user's choices, and what the server last said it offers.
struct SavedProfile {
  struct Offered {
    std::string id;
    std::string name;
    // On by the server's default. The user's choice is TunnelChoices::services.
    bool selected = false;

    bool operator==(const Offered&) const = default;
  };

  std::string profile;
  app::TunnelChoices choices;
  std::vector<Offered> catalog;
  bool start_with_computer = false;
};

// Keeps it in one file that only root can read, because the profile holds the user's secret.
class ProfileStore {
public:
  explicit ProfileStore(std::filesystem::path path) : path_(std::move(path)) {}

  // Nothing when there is none, or when it is damaged.
  std::optional<SavedProfile> load() const;
  bool save(const SavedProfile& p) const;
  bool remove() const;

private:
  std::filesystem::path path_;
};

}
