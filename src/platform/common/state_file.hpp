#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace roommate::platform {

// The changes the client has made to the system, one line each, written before each change. After a crash
// the next start reads them and undoes what is left.
class StateFile {
public:
  explicit StateFile(std::filesystem::path path) : path_(std::move(path)) {}
  void add(const std::string& line);
  void remove(const std::string& line);
  // Oldest first.
  std::vector<std::string> lines() const;
  void clear();
  const std::filesystem::path& path() const noexcept { return path_; }

private:
  std::filesystem::path path_;
};

}
