#pragma once

#include "admin/json.hpp"

#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "app_error.hpp"
#include "server/stats.hpp"

namespace roommated {

using Bytes = roommate::admin::Bytes;

// What each user moved through the server: this calendar month (UTC) and in all. Kept across
// restarts in server.usage (/var/lib/roommated/usage.toml).
struct UsageFile {
  // "YYYY-MM": the month `month` counts.
  std::string month;
  std::map<std::string, Bytes> this_month;
  std::map<std::string, Bytes> total;
};

std::string month_of(std::time_t t);

// A missing file is an empty one.
std::expected<UsageFile, roommate::app::AppError> load_usage(const std::filesystem::path& path);
std::string render_usage(const UsageFile& u);
bool save_usage(const std::filesystem::path& path, const UsageFile& u);

// Adds what the running server reports to the file's counts. The server counts from its start, so
// each call adds only what moved since the previous one. A new month starts this month's counts
// over.
class UsageBook {
public:
  explicit UsageBook(UsageFile start) : file_(std::move(start)) {}
  void add(const std::vector<roommate::server::UserTraffic>& since_start, const std::string& month);
  const UsageFile& file() const noexcept { return file_; }

private:
  UsageFile file_;
  std::map<std::string, Bytes> seen_;
};

}
