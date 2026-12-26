#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "commands/remote.hpp"

using namespace roommated;
using Words = std::vector<std::string>;

namespace {

std::string refused(const Words& w) {
  auto r = remote_args(w);
  return r ? std::string() : r.error();
}

}

TEST(Remote, SplitsLikeAShellWithoutExpanding) {
  EXPECT_EQ(*split_command("roommated  user add ivan"), (Words{"roommated", "user", "add", "ivan"}));
  EXPECT_EQ(*split_command("a 'b c' \"d \\\"e\\\"\" f\\ g"), (Words{"a", "b c", "d \"e\"", "f g"}));
  EXPECT_EQ(*split_command("x '$(id)' `id` $HOME;ls"), (Words{"x", "$(id)", "`id`", "$HOME;ls"}));
  EXPECT_EQ(*split_command("x ''"), (Words{"x", ""}));
  EXPECT_FALSE(split_command("x 'open"));
  EXPECT_FALSE(split_command("x \"open"));
  EXPECT_TRUE(split_command("")->empty());
}

TEST(Remote, AllowsOnlyRoommatedCommands) {
  EXPECT_EQ(*remote_args({"roommated", "user", "add", "ivan", "--json"}), (Words{"user", "add", "ivan", "--json"}));
  EXPECT_EQ(*remote_args({"sudo", "-n", "/usr/sbin/roommated", "status", "--json"}), (Words{"status", "--json"}));
  EXPECT_NE(refused({"roommated", "--reality-keygen"}), "");
  EXPECT_EQ(*remote_args({"sudo", "-n", "roommated", "restart"}), (Words{"restart"}));
  EXPECT_NE(refused({"sh"}), "");
  EXPECT_NE(refused({"bash", "-c", "roommated status"}), "");
  EXPECT_NE(refused({"/tmp/roommated", "status"}), "");
  EXPECT_NE(refused({"sudo", "roommated", "status"}), "");
  EXPECT_NE(refused({"roommated"}), "");
  EXPECT_NE(refused({"roommated", "--reality-keygen"}), "");
  EXPECT_NE(refused({"roommated", "--check"}), "");
  EXPECT_NE(refused({"roommated", "remote"}), "");
}

TEST(Remote, RefusesChoosingFiles) {
  EXPECT_NE(refused({"roommated", "-c", "/tmp/x.toml", "status"}), "");
  EXPECT_NE(refused({"roommated", "status", "--config", "/tmp/x.toml"}), "");
  EXPECT_NE(refused({"roommated", "config", "set", "server.users", "/root/.ssh/authorized_keys"}), "");
  EXPECT_NE(refused({"roommated", "config", "set", "--json", "server.users", "/x"}), "");
  EXPECT_NE(refused({"roommated", "config", "unset", "routing.catalog"}), "");
  EXPECT_EQ(refused({"roommated", "config", "set", "tunnel.mtu", "1400", "--json"}), "");
  EXPECT_EQ(refused({"roommated", "config", "get", "server.users"}), "");
  EXPECT_NE(refused({"roommated", "config", "set", "tunnel.mtu", "1400", "server.users", "/x", "--json"}), "");
  EXPECT_EQ(refused({"roommated", "config", "set", "tunnel.mtu", "1400", "reality.enabled", "true"}), "");
}
