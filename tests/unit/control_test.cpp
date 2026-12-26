#include <gtest/gtest.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <string>

#include "service/control.hpp"

using namespace roommated;

namespace {

struct TempDir {
  std::filesystem::path dir;
  TempDir() {
    static std::atomic<int> n{0};
    dir = std::filesystem::temp_directory_path() /
          ("roommate-control-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
    std::filesystem::create_directories(dir);
  }
  ~TempDir() { std::filesystem::remove_all(dir); }
};

}

TEST(Control, StaleSocketFileIsReplaced) {
  TempDir t;
  const auto path = t.dir / "control.sock";
  // A socket file left behind by a server that died: bound, never unlinked, nobody listening.
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
  ASSERT_EQ(::bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)), 0);
  ::close(fd);
  ASSERT_TRUE(std::filesystem::exists(path));

  auto server = ControlServer::start(path, [](std::string_view) { return std::string("ok"); });
  ASSERT_TRUE(server) << server.error();
  EXPECT_EQ(ask_server(path, "ping").line, "ok");
}

TEST(Control, SecondServerOnTheSamePathIsRefused) {
  TempDir t;
  const auto path = t.dir / "control.sock";
  auto first = ControlServer::start(path, [](std::string_view) { return std::string("ok"); });
  ASSERT_TRUE(first) << first.error();
  auto second = ControlServer::start(path, [](std::string_view) { return std::string("ok"); });
  EXPECT_FALSE(second);
  EXPECT_EQ(ask_server(path, "ping").line, "ok");
}

TEST(Control, OtherFileIsNotReplaced) {
  TempDir t;
  const auto path = t.dir / "control.sock";
  {
    std::FILE* f = std::fopen(path.c_str(), "w");
    std::fclose(f);
  }
  EXPECT_FALSE(ControlServer::start(path, [](std::string_view) { return std::string("ok"); }));
  EXPECT_TRUE(std::filesystem::is_regular_file(path));
}

TEST(Control, StoppingRemovesTheSocketFile) {
  TempDir t;
  const auto path = t.dir / "control.sock";
  {
    auto server = ControlServer::start(path, [](std::string_view) { return std::string("ok"); });
    ASSERT_TRUE(server) << server.error();
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_EQ(std::filesystem::status(path).permissions() & std::filesystem::perms::all,
              std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  }
  EXPECT_FALSE(std::filesystem::exists(path));
  EXPECT_EQ(ask_server(path, "ping").kind, ControlReply::Kind::not_running);
}

TEST(Control, LineWithoutNewlineGetsNoReply) {
  TempDir t;
  const auto path = t.dir / "control.sock";
  bool called = false;
  auto server = ControlServer::start(path, [&](std::string_view) {
    called = true;
    return std::string("ok");
  });
  ASSERT_TRUE(server) << server.error();
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
  ASSERT_EQ(::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)), 0);
  const std::string junk(1000, 'x');
  (void)!::send(fd, junk.data(), junk.size(), MSG_NOSIGNAL);
  char c = 0;
  EXPECT_LE(::recv(fd, &c, 1, 0), 0);
  ::close(fd);
  EXPECT_FALSE(called);
  // Still serving afterwards.
  EXPECT_EQ(ask_server(path, "ping").line, "ok");
}
