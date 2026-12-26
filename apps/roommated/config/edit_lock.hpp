#pragma once

#include <chrono>
#include <expected>
#include <filesystem>
#include <string>

namespace roommated {

// An exclusive lock taken by every command that edits the server's files, so two of them at once
// cannot overwrite each other's change. It is a flock on FILE.lock: server.toml.lock for users,
// settings, `catalog add` and `setup`, ranges.toml.lock for `catalog refresh` (which runs as the
// server's account and writes only that file). Released when the object goes away or the process ends.
class EditLock {
public:
  EditLock() = default;
  EditLock(EditLock&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
  EditLock& operator=(EditLock&& other) noexcept;
  EditLock(const EditLock&) = delete;
  EditLock& operator=(const EditLock&) = delete;
  ~EditLock();

private:
  friend std::expected<EditLock, std::string> lock_edits(const std::filesystem::path&, std::chrono::milliseconds);
  explicit EditLock(int fd) : fd_(fd) {}
  int fd_ = -1;
};

std::filesystem::path lock_path(const std::filesystem::path& file);

// Waits up to `wait` for the lock. The error is for people; when another command holds the lock it
// starts with "busy".
std::expected<EditLock, std::string> lock_edits(const std::filesystem::path& file,
                                                std::chrono::milliseconds wait = std::chrono::seconds(5));

}
