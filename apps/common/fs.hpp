#pragma once

#include <sys/types.h>

#include <filesystem>
#include <optional>
#include <string>

namespace roommate::app {

std::optional<std::string> read_file(const std::filesystem::path& path);

// Writes a temporary file next to `path` (created 0600, never readable by others while it is
// written), syncs it, sets mode and owner, then renames it over `path`. The owner is set only when
// running as root.
bool write_file_atomic(const std::filesystem::path& path, const std::string& content, mode_t mode, uid_t uid,
                       gid_t gid);

// As write_file_atomic, keeping the mode and owner of the file it replaces; a new file gets
// `new_mode` and the caller's owner.
bool write_file_like(const std::filesystem::path& path, const std::string& content, mode_t new_mode);

}
