#include <gtest/gtest.h>

#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

#include "commands/status.hpp"
#include "commands/users_cli.hpp"
#include "fs.hpp"
#include "service/usage.hpp"

using namespace roommated;
using roommate::server::UserTraffic;

namespace {

struct TempDir {
  std::filesystem::path dir;
  TempDir() {
    static std::atomic<int> n{0};
    dir = std::filesystem::temp_directory_path() /
          ("roommate-usage-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
    std::filesystem::create_directories(dir);
  }
  ~TempDir() { std::filesystem::remove_all(dir); }
};

UserTraffic t(const std::string& user, std::uint64_t up, std::uint64_t down, unsigned connected = 0) {
  return {user, up, down, connected};
}

}

TEST(Usage, MonthOfIsUtc) {
  EXPECT_EQ(month_of(0), "1970-01");
  EXPECT_EQ(month_of(1767225599), "2025-12");
  EXPECT_EQ(month_of(1767225600), "2026-01");
}

TEST(Usage, BookAddsOnlyWhatMovedSinceTheLastCall) {
  UsageFile start;
  start.month = "2026-12";
  start.this_month["ivan"] = {100, 1000};
  start.total["ivan"] = {500, 5000};
  UsageBook book(start);
  book.add({t("ivan", 10, 20)}, "2026-12");
  book.add({t("ivan", 15, 50), t("olga", 1, 2)}, "2026-12");
  const auto& f = book.file();
  EXPECT_EQ(f.this_month.at("ivan").up, 115u);
  EXPECT_EQ(f.this_month.at("ivan").down, 1050u);
  EXPECT_EQ(f.total.at("ivan").up, 515u);
  EXPECT_EQ(f.total.at("ivan").down, 5050u);
  EXPECT_EQ(f.this_month.at("olga").down, 2u);
  book.add({t("ivan", 15, 50), t("olga", 1, 2)}, "2026-12");
  EXPECT_EQ(book.file().this_month.at("ivan").up, 115u);
}

TEST(Usage, NewMonthStartsOver) {
  UsageFile start;
  start.month = "2026-11";
  start.this_month["ivan"] = {100, 1000};
  start.total["ivan"] = {100, 1000};
  UsageBook book(start);
  book.add({t("ivan", 5, 7)}, "2026-12");
  EXPECT_EQ(book.file().month, "2026-12");
  EXPECT_EQ(book.file().this_month.at("ivan").up, 5u);
  EXPECT_EQ(book.file().total.at("ivan").up, 105u);
}

TEST(Usage, FileRoundTripAndMissingFile) {
  TempDir d;
  const auto path = d.dir / "usage.toml";
  auto empty = load_usage(path);
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->month.empty());
  UsageFile u;
  u.month = "2026-12";
  u.this_month["ivan"] = {1, 2};
  u.this_month["a \"quoted\" name"] = {3, 4};
  u.total["ivan"] = {10, 20000000000ull};
  ASSERT_TRUE(save_usage(path, u));
  auto back = load_usage(path);
  ASSERT_TRUE(back) << back.error().text();
  EXPECT_EQ(back->month, "2026-12");
  EXPECT_EQ(back->this_month.at("a \"quoted\" name").down, 4u);
  EXPECT_EQ(back->total.at("ivan").down, 20000000000ull);
  ASSERT_TRUE(roommate::app::write_file_like(path, "month = [\n", 0600));
  EXPECT_FALSE(load_usage(path));
}

TEST(Usage, LiveStatusMergesBookAndConnections) {
  UsageFile u;
  u.month = "2026-12";
  u.this_month["ivan"] = {1, 2};
  u.total["ivan"] = {3, 4};
  u.total["old"] = {5, 6};
  const auto s = live_status(1000, u, {t("ivan", 0, 0, 2), t("new", 0, 0, 1)}, 3, 7);
  const auto back = decode_live(encode_live(s));
  ASSERT_TRUE(back);
  EXPECT_EQ(back->started, 1000);
  EXPECT_EQ(back->sessions, 3u);
  EXPECT_EQ(back->streams_open, 7u);
  ASSERT_EQ(back->users.size(), 3u);
  EXPECT_EQ(back->users[0].name, "ivan");
  EXPECT_EQ(back->users[0].connected, 2u);
  EXPECT_EQ(back->users[0].month.down, 2u);
  EXPECT_EQ(back->users[0].total.up, 3u);
  EXPECT_EQ(back->users[1].name, "new");
  EXPECT_EQ(back->users[1].connected, 1u);
  EXPECT_EQ(back->users[2].name, "old");
  EXPECT_EQ(back->users[2].connected, 0u);
  EXPECT_EQ(encode_live(s).find('\n'), std::string::npos);
}

TEST(Usage, StatusOfAStoppedServerReadsTheFile) {
  TempDir d;
  const auto cfg = d.dir / "server.toml";
  ASSERT_TRUE(roommate::app::write_file_like(
      cfg,
      "[tunnel]\npool = \"10.66.0.0/24\"\n[websocket]\nenabled = true\nlisten = \"unix:/run/x.sock\"\npath = \"/t\"\n"
      "[server]\nusers = \"" +
          (d.dir / "users.toml").string() + "\"\ncontrol = \"" + (d.dir / "control.sock").string() + "\"\nusage = \"" +
          (d.dir / "usage.toml").string() + "\"\n",
      0600));
  auto olga = make_user("olga");
  olga.enabled = false;
  ASSERT_TRUE(roommate::app::write_file_like(d.dir / "users.toml", render_users({make_user("ivan"), olga}), 0600));
  UsageFile u;
  u.month = month_of(std::time(nullptr));
  u.this_month["ivan"] = {11, 22};
  u.total["ivan"] = {33, 44};
  ASSERT_TRUE(save_usage(d.dir / "usage.toml", u));
  std::string arg = "--json";
  char* argv[] = {arg.data()};
  testing::internal::CaptureStdout();
  const int code = status_command(cfg, 1, argv);
  const auto out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(code, 0);
  EXPECT_NE(out.find("\"configured\":true"), std::string::npos) << out;
  EXPECT_NE(out.find("\"running\":false"), std::string::npos) << out;
  EXPECT_NE(out.find("\"websocket\":{\"listen\":\"unix:/run/x.sock\",\"path\":\"/t\""), std::string::npos) << out;
  EXPECT_EQ(out.find("\"reality\""), std::string::npos) << out;
  EXPECT_NE(out.find("{\"name\":\"ivan\",\"enabled\":true,\"connected\":0,\"month\":{\"up\":11,\"down\":22},"
                     "\"total\":{\"up\":33,\"down\":44}}"),
            std::string::npos)
      << out;
  EXPECT_NE(out.find("{\"name\":\"olga\",\"enabled\":false"), std::string::npos) << out;
}

TEST(Usage, StatusWithoutConfigurationSaysNotSetUp) {
  TempDir d;
  std::string arg = "--json";
  char* argv[] = {arg.data()};
  testing::internal::CaptureStdout();
  const int code = status_command(d.dir / "missing.toml", 1, argv);
  const auto out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(code, 0);
  EXPECT_NE(out.find("\"configured\":false"), std::string::npos) << out;
}

TEST(Usage, StatusSaysWhatIsWrongInTheConfiguration) {
  TempDir d;
  const auto cfg = d.dir / "server.toml";
  std::string arg = "--json";
  char* argv[] = {arg.data()};
  ASSERT_TRUE(roommate::app::write_file_like(cfg, "[reality]\nenabled = true\n", 0600));
  testing::internal::CaptureStdout();
  int code = status_command(cfg, 1, argv);
  auto out = testing::internal::GetCapturedStdout();
  EXPECT_NE(code, 0);
  EXPECT_NE(out.find("\"error\""), std::string::npos) << out;

  ASSERT_TRUE(roommate::app::write_file_like(cfg, "[reality\n", 0600));
  testing::internal::CaptureStdout();
  code = status_command(cfg, 1, argv);
  out = testing::internal::GetCapturedStdout();
  EXPECT_NE(code, 0);
  EXPECT_NE(out.find("\"error\""), std::string::npos) << out;
}
