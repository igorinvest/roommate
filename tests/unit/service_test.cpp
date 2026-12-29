#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "client/profile/import_link.hpp"
#include "controller.hpp"
#include "protocol.hpp"
#include "saved_profile.hpp"

namespace {

using namespace roommate::service;
namespace client = roommate::client;

std::string profile_at(int port) {
  return "token = \"abcdefghijklmnopqrstuvwxyz012345\"\n"
         "secret = \"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\n"
         "[websocket]\nserver = \"127.0.0.1\"\nport = " +
         std::to_string(port) + "\n";
}

const std::string profile = profile_at(9);

SavedServer server(std::string id, std::string text) {
  SavedServer s;
  s.id = std::move(id);
  s.profile = std::move(text);
  return s;
}

std::string problem_of(std::string_view line) {
  const auto r = parse_request(line);
  return r ? "" : r.error().problem;
}

class ServiceFiles : public testing::Test {
protected:
  void SetUp() override {
    dir = std::filesystem::path(testing::TempDir()) / ("service-" + std::to_string(std::random_device{}()));
    ASSERT_TRUE(std::filesystem::create_directory(dir));
  }
  void TearDown() override { std::filesystem::remove_all(dir); }

  std::filesystem::path dir;
};

class ServiceController : public ServiceFiles {
protected:
  void SetUp() override {
    ServiceFiles::SetUp();
    loop = std::move(*roommate::core::Loop::create());
    controller = make();
  }
  std::unique_ptr<Controller> make() {
    return std::make_unique<Controller>(
        *loop, ProfileStore(dir / "profile.json"), dir / "state",
        Controller::Listener{.state = [](const State&) {}, .services = [](const auto&) {}});
  }
  std::string refusal(std::string_view line) {
    const auto request = parse_request(line);
    if (!request) {
      return "not a request";
    }
    const auto done = controller->handle(*request);
    return done ? "" : done.error();
  }
  void import(int port = 9) {
    Request r;
    r.command = Command::import_profile;
    r.profile = client::import_link::make(profile_at(port));
    ASSERT_TRUE(controller->handle(r));
  }
  // One about the server at this place, with `more` in it.
  std::string refusal(const std::string& request, std::size_t at, const std::string& more = "") {
    return refusal(R"({"id":1,"request":")" + request + R"(","server":")" + controller->state().servers.at(at).id +
                   '"' + more + '}');
  }
  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto& s : controller->state().servers) {
      out.push_back(s.name + (s.on ? "" : " off"));
    }
    return out;
  }

  std::unique_ptr<roommate::core::Loop> loop;
  std::unique_ptr<Controller> controller;
};

}

TEST(ServiceRequest, WhatIsNotARequestIsRefused) {
  EXPECT_EQ(problem_of(R"({"id":1,"request":"connect"})"), "");
  for (const char* line :
       {"", "connect", "[]", "{", R"({"id":1,"request":"connect")", R"({"id":"1","request":"connect"})",
        R"({"id":1,"request":"connect","file":"/etc/shadow"})"}) {
    EXPECT_EQ(problem_of(line), "not a request") << line;
  }
  EXPECT_EQ(problem_of(R"({"id":1})"), "unknown request");
  EXPECT_EQ(problem_of(R"({"id":1,"request":"confirm"})"), "there is no ticket in the request");
  EXPECT_EQ(problem_of(R"({"id":1,"request":"Connect"})"), "unknown request");
  EXPECT_EQ(problem_of(R"({"id":1,"request":"set","routing":"none"})"), "not one of the allowed values");
  EXPECT_EQ(problem_of(R"({"id":1,"request":"set","way":"ws"})"), "not one of the allowed values");
  EXPECT_EQ(problem_of(R"({"id":1,"request":"set","path":"packet"})"), "not one of the allowed values");
}

TEST(ServiceRequest, ARequestWithoutWhatItNeedsIsRefused) {
  EXPECT_NE(problem_of(R"({"id":1,"request":"import"})"), "");
  EXPECT_NE(problem_of(R"({"id":1,"request":"import","profile":""})"), "");
  EXPECT_NE(problem_of(R"({"id":1,"request":"import","profile":")" + std::string(max_profile + 1, 'a') + R"("})"), "");
  EXPECT_NE(problem_of(R"({"id":1,"request":"select","on":true})"), "");
  EXPECT_NE(problem_of(R"({"id":1,"request":"select","services":["a"]})"), "");
  EXPECT_NE(problem_of(R"({"id":1,"request":"select","services":[],"on":true})"), "");
  for (const char* what : {"remove_profile", "choose", "use", "arrange"}) {
    EXPECT_NE(problem_of(R"({"id":1,"on":true,"request":")" + std::string(what) + R"("})"), "") << what;
  }
  EXPECT_NE(problem_of(R"({"id":1,"request":"use","server":"a"})"), "");
}

TEST(ServiceRequest, OnlyAnAdministratorDecidesWhereTrafficGoes) {
  EXPECT_TRUE(needs_administrator(Command::import_profile));
  EXPECT_TRUE(needs_administrator(Command::remove_profile));
  EXPECT_FALSE(needs_administrator(Command::connect));
}

TEST_F(ServiceFiles, ADamagedProfileIsNoProfile) {
  const ProfileStore store(dir / "profile.json");
  EXPECT_TRUE(store.load().servers.empty());
  ASSERT_TRUE(store.save({.servers = {server("a", profile)}}));
  EXPECT_EQ(store.load().servers.size(), 1U);
#ifndef _WIN32  // where the folder decides who may read it
  EXPECT_EQ(std::filesystem::status(dir / "profile.json").permissions(),
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
#endif
  // Only the damaged one is lost, and an identifier never leads to another folder.
  ASSERT_TRUE(store.save(
      {.servers = {server("a", "token = 1"), server("b", profile), server("../c", profile), server("b", profile)}}));
  const auto left = store.load();
  ASSERT_EQ(left.servers.size(), 1U);
  EXPECT_EQ(left.servers[0].id, "b");
  std::ofstream(dir / "profile.json") << R"({"servers":")";
  EXPECT_TRUE(store.load().servers.empty());
}

TEST_F(ServiceController, NothingWorksWithoutAProfile) {
  EXPECT_NE(refusal(R"({"id":1,"request":"connect"})"), "");
  EXPECT_NE(refusal(R"({"id":1,"request":"set","quic":false})"), "");
  EXPECT_NE(refusal(R"({"id":1,"request":"select","services":["a"],"on":true})"), "");
  EXPECT_EQ(controller->state().phase, "no-profile");
}

TEST_F(ServiceController, ABadProfileLeavesTheOldOne) {
  import();
  EXPECT_NE(refusal(R"({"id":1,"request":"import","profile":"roommate://import/!!"})"), "");
  EXPECT_NE(refusal(R"({"id":1,"request":"import","profile":"https://example.org"})"), "");
  EXPECT_NE(refusal(R"({"id":1,"request":"import","profile":"  "})"), "");
  EXPECT_EQ(controller->state().phase, "disconnected");
  EXPECT_EQ(controller->state().server, "127.0.0.1");
  EXPECT_EQ(make()->state().server, "127.0.0.1");
}

TEST_F(ServiceController, WhatTheServerDoesNotOfferIsRefused) {
  import();
  EXPECT_EQ(refusal(R"({"id":1,"request":"set","way":"websocket"})"), "");
  EXPECT_NE(refusal(R"({"id":1,"request":"set","way":"reality"})"), "");
  EXPECT_EQ(controller->state().way, "websocket");
}

TEST_F(ServiceController, TheLastServiceStaysOn) {
  auto one = server("s", profile);
  one.catalog = {{"a", "A", true}, {"b", "B", false}};
  ASSERT_TRUE(ProfileStore(dir / "profile.json").save({.servers = {one}}));
  controller = make();
  EXPECT_NE(refusal(R"({"id":1,"request":"select","services":["a"],"on":false})"), "");
  EXPECT_EQ(refusal(R"({"id":1,"request":"select","services":["b"],"on":true})"), "");
  EXPECT_EQ(refusal(R"({"id":1,"request":"select","services":["a"],"on":false})"), "");
  EXPECT_EQ(controller->services(), (std::vector<Service>{{"a", "A", false}, {"b", "B", true}}));
}

TEST_F(ServiceController, AProfileThatWasRemovedIsGone) {
  import();
  EXPECT_EQ(refusal("remove_profile", 0), "");
  EXPECT_FALSE(std::filesystem::exists(dir / "profile.json"));
  EXPECT_NE(refusal(R"({"id":1,"request":"connect"})"), "");
}

TEST_F(ServiceController, AServerThatIsNotThereIsRefused) {
  import();
  for (const char* what : {"remove_profile", "choose", "use", "arrange"}) {
    EXPECT_NE(refusal(R"({"id":1,"on":false,"server":"other","request":")" + std::string(what) + R"("})"), "") << what;
  }
  EXPECT_EQ(names(), (std::vector<std::string>{"127.0.0.1:9"}));
}

TEST_F(ServiceController, AnotherProfileForTheSameServerIsNotAnotherServer) {
  import(9);
  import(10);
  import(9);
  EXPECT_EQ(names(), (std::vector<std::string>{"127.0.0.1:9", "127.0.0.1:10"}));
}

TEST_F(ServiceController, OneServerStaysOn) {
  import(9);
  import(10);
  EXPECT_EQ(refusal("use", 0, R"(,"on":false)"), "");
  EXPECT_NE(refusal("use", 1, R"(,"on":false)"), "");
  EXPECT_EQ(names(), (std::vector<std::string>{"127.0.0.1:9 off", "127.0.0.1:10"}));
  // Without the only one that is on, another one is.
  EXPECT_EQ(refusal("remove_profile", 1), "");
  EXPECT_EQ(names(), (std::vector<std::string>{"127.0.0.1:9"}));
}

TEST_F(ServiceController, NotMoreServersAreOnThanWork) {
  for (int port = 1; port <= 6; ++port) {
    import(port);
  }
  EXPECT_FALSE(controller->state().servers.at(5).on);
  EXPECT_NE(refusal("use", 5, R"(,"on":true)"), "");
  EXPECT_FALSE(make()->state().servers.at(5).on);
}

TEST_F(ServiceController, AServerIsNotMovedOutOfTheList) {
  import(9);
  import(10);
  import(11);
  EXPECT_EQ(refusal("arrange", 0, R"(,"by":2147483647)"), "");
  EXPECT_EQ(names(), (std::vector<std::string>{"127.0.0.1:10", "127.0.0.1:11", "127.0.0.1:9"}));
  EXPECT_EQ(refusal("arrange", 1, R"(,"by":-2147483648)"), "");
  EXPECT_EQ(names(), (std::vector<std::string>{"127.0.0.1:11", "127.0.0.1:10", "127.0.0.1:9"}));
}

TEST_F(ServiceController, SettingsOfOneServerLeaveTheOthers) {
  auto one = server("a", profile_at(9));
  auto two = server("b", profile_at(10));
  one.catalog = two.catalog = {{"x", "X", true}, {"y", "Y", true}};
  ASSERT_TRUE(ProfileStore(dir / "profile.json").save({.servers = {one, two}}));
  controller = make();
  EXPECT_EQ(refusal(R"({"id":1,"request":"choose","server":"b"})"), "");
  EXPECT_EQ(refusal(R"({"id":1,"request":"select","services":["x"],"on":false})"), "");
  EXPECT_EQ(controller->services(), (std::vector<Service>{{"x", "X", false}, {"y", "Y", true}}));
  EXPECT_EQ(refusal(R"({"id":1,"request":"choose","server":"a"})"), "");
  EXPECT_EQ(controller->services(), (std::vector<Service>{{"x", "X", true}, {"y", "Y", true}}));
}

// The profile comes from somebody else, and the service that uses it may do anything on this computer.
TEST(TunnelSettings, AProfileNamesNoFile) {
  const auto p = client::parse_profile(profile + "ca_file = \"/etc/shadow\"\n");
  ASSERT_TRUE(p);
  ASSERT_EQ(p->websocket->ca_file, "/etc/shadow");
  EXPECT_EQ(roommate::app::tunnel_settings(*p).ca_file, "");
}
