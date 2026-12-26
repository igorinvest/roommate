#define TOML_EXCEPTIONS 0
#include "service/usage.hpp"

#include <sstream>

#include <toml++/toml.hpp>

#include "config/toml_edit.hpp"
#include "fs.hpp"

namespace roommated {

std::string month_of(std::time_t t) {
  std::tm tm{};
  ::gmtime_r(&t, &tm);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d", tm.tm_year + 1900, tm.tm_mon + 1);
  return buf;
}

std::expected<UsageFile, roommate::app::AppError> load_usage(const std::filesystem::path& path) {
  UsageFile out;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return out;
  }
  auto parsed = toml::parse_file(path.string());
  if (!parsed) {
    return std::unexpected(roommate::app::AppError{path.string(),
                                                   "line " + std::to_string(parsed.error().source().begin.line),
                                                   std::string(parsed.error().description())});
  }
  const auto& t = parsed.table();
  out.month = t["month"].value_or(std::string());
  auto read = [&](std::string_view section, std::map<std::string, Bytes>& into) {
    const auto* tbl = t[section].as_table();
    if (tbl == nullptr) {
      return;
    }
    for (const auto& [name, node] : *tbl) {
      const auto* row = node.as_table();
      if (row == nullptr) {
        continue;
      }
      Bytes b;
      b.up = static_cast<std::uint64_t>(std::max<std::int64_t>(0, (*row)["up"].value_or(std::int64_t{0})));
      b.down = static_cast<std::uint64_t>(std::max<std::int64_t>(0, (*row)["down"].value_or(std::int64_t{0})));
      into[std::string(name.str())] = b;
    }
  };
  read("month_bytes", out.this_month);
  read("total_bytes", out.total);
  return out;
}

std::string render_usage(const UsageFile& u) {
  std::ostringstream o;
  o << "# Bytes each user moved through the server, written by roommated. up = from the user.\n";
  o << "month = " << toml_str(u.month) << "\n";
  auto table = [&](const char* section, const std::map<std::string, Bytes>& rows) {
    o << "\n[" << section << "]\n";
    for (const auto& [name, b] : rows) {
      o << toml_str(name) << " = { up = " << b.up << ", down = " << b.down << " }\n";
    }
  };
  table("month_bytes", u.this_month);
  table("total_bytes", u.total);
  return o.str();
}

bool save_usage(const std::filesystem::path& path, const UsageFile& u) {
  return roommate::app::write_file_like(path, render_usage(u), 0600);
}

void UsageBook::add(const std::vector<roommate::server::UserTraffic>& since_start, const std::string& month) {
  if (file_.month != month) {
    file_.month = month;
    file_.this_month.clear();
  }
  for (const auto& t : since_start) {
    auto& seen = seen_[t.user_id];
    const Bytes delta{t.up >= seen.up ? t.up - seen.up : t.up, t.down >= seen.down ? t.down - seen.down : t.down};
    seen = {t.up, t.down};
    if (delta.up == 0 && delta.down == 0) {
      continue;
    }
    auto& m = file_.this_month[t.user_id];
    m.up += delta.up;
    m.down += delta.down;
    auto& all = file_.total[t.user_id];
    all.up += delta.up;
    all.down += delta.down;
  }
}

}
