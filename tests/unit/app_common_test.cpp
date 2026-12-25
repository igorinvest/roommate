#include <gtest/gtest.h>

#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>

#include "fs.hpp"
#include "proc.hpp"

namespace fs = std::filesystem;

namespace {

fs::path temp_dir() {
  auto d = fs::temp_directory_path() / ("roommate-app-test-" + std::to_string(::getpid()));
  fs::create_directories(d);
  return d;
}

mode_t mode_of(const fs::path& p) {
  struct stat st {};
  ::stat(p.c_str(), &st);
  return st.st_mode & 07777;
}

}

TEST(AppFs, WritesAtomicallyWithTheMode) {
  const auto d = temp_dir();
  const auto f = d / "a.toml";
  ASSERT_TRUE(roommate::app::write_file_atomic(f, "one\n", 0640, ::geteuid(), ::getegid()));
  EXPECT_EQ(roommate::app::read_file(f), "one\n");
  EXPECT_EQ(mode_of(f), 0640u);
  EXPECT_FALSE(fs::exists(d / "a.toml.new"));
  fs::remove_all(d);
}

TEST(AppFs, WriteLikeKeepsTheModeAndNewFilesArePrivate) {
  const auto d = temp_dir();
  const auto f = d / "users.toml";
  ASSERT_TRUE(roommate::app::write_file_like(f, "secret\n", 0600));
  EXPECT_EQ(mode_of(f), 0600u);
  ::chmod(f.c_str(), 0640);
  ASSERT_TRUE(roommate::app::write_file_like(f, "secret 2\n", 0600));
  EXPECT_EQ(mode_of(f), 0640u);
  EXPECT_EQ(roommate::app::read_file(f), "secret 2\n");
  fs::remove_all(d);
}

TEST(AppFs, FailedWriteLeavesNoTemporaryFile) {
  const auto d = temp_dir();
  EXPECT_FALSE(roommate::app::write_file_atomic(d / "missing-dir" / "x", "x", 0600, ::geteuid(), ::getegid()));
  EXPECT_FALSE(fs::exists(d / "missing-dir"));
  EXPECT_FALSE(roommate::app::read_file(d / "nothing"));
  fs::remove_all(d);
}

TEST(AppProc, RunsWithoutAShell) {
  EXPECT_EQ(roommate::app::run({"true"}), 0);
  EXPECT_EQ(roommate::app::run({"false"}), 1);
  EXPECT_EQ(roommate::app::run({"/nonexistent/program"}), 127);
  EXPECT_EQ(roommate::app::capture({"echo", "a b;c"}), "a b;c\n");
  EXPECT_FALSE(roommate::app::capture({"false"}));
  EXPECT_EQ(roommate::app::join({"a", "b"}), "a b");
}
