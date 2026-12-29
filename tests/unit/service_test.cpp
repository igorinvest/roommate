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

const std::string profile =
    "token = \"abcdefghijklmnopqrstuvwxyz012345\"\n"
    "secret = \"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\n"
    "[websocket]\nserver = \"127.0.0.1\"\nport = 9\n";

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
  void import() {
    Request r;
    r.command = Command::import_profile;
    r.profile = client::import_link::make(profile);
    ASSERT_TRUE(controller->handle(r));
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
}

TEST(ServiceRequest, OnlyAnAdministratorDecidesWhereTrafficGoes) {
  EXPECT_TRUE(needs_administrator(Command::import_profile));
  EXPECT_TRUE(needs_administrator(Command::remove_profile));
  EXPECT_FALSE(needs_administrator(Command::connect));
}

TEST_F(ServiceFiles, ADamagedProfileIsNoProfile) {
  const ProfileStore store(dir / "profile.json");
  EXPECT_FALSE(store.load());
  ASSERT_TRUE(store.save({.profile = profile, .choices = {}, .catalog = {}}));
  EXPECT_TRUE(store.load());
#ifndef _WIN32  // where the folder decides who may read it
  EXPECT_EQ(std::filesystem::status(dir / "profile.json").permissions(),
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
#endif
  ASSERT_TRUE(store.save({.profile = "token = 1", .choices = {}, .catalog = {}}));
  EXPECT_FALSE(store.load());
  std::ofstream(dir / "profile.json") << R"({"profile":")";
  EXPECT_FALSE(store.load());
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
  SavedProfile saved{.profile = profile, .choices = {}, .catalog = {{"a", "A", true}, {"b", "B", false}}};
  ASSERT_TRUE(ProfileStore(dir / "profile.json").save(saved));
  controller = make();
  EXPECT_NE(refusal(R"({"id":1,"request":"select","services":["a"],"on":false})"), "");
  EXPECT_EQ(refusal(R"({"id":1,"request":"select","services":["b"],"on":true})"), "");
  EXPECT_EQ(refusal(R"({"id":1,"request":"select","services":["a"],"on":false})"), "");
  EXPECT_EQ(controller->services(), (std::vector<Service>{{"a", "A", false}, {"b", "B", true}}));
}

TEST_F(ServiceController, AProfileThatWasRemovedIsGone) {
  import();
  EXPECT_EQ(refusal(R"({"id":1,"request":"remove_profile"})"), "");
  EXPECT_FALSE(std::filesystem::exists(dir / "profile.json"));
  EXPECT_NE(refusal(R"({"id":1,"request":"connect"})"), "");
}

// The profile comes from somebody else, and the service that uses it may do anything on this computer.
TEST(TunnelSettings, AProfileNamesNoFile) {
  const auto p = client::parse_profile(profile + "ca_file = \"/etc/shadow\"\n");
  ASSERT_TRUE(p);
  ASSERT_EQ(p->websocket->ca_file, "/etc/shadow");
  EXPECT_EQ(roommate::app::tunnel_settings(*p).ca_file, "");
}
