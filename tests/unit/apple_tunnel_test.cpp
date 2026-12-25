#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "client/profile/import_link.hpp"
#include "core/base/errc.hpp"
#include "platform/apple/tunnel.h"

namespace {

const std::string profile =
    "token = \"abcdefghijklmnopqrstuvwxyz012345\"\n"
    "secret = \"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"\nservices = [\"video\"]\n"
    "[websocket]\nserver = \"127.0.0.1\"\nport = 9\n";

std::string take(char* s) {
  std::string out = s != nullptr ? s : "";
  rm_string_free(s);
  return out;
}

}

TEST(AppleTunnel, ValidProfileGivesASummary) {
  char* summary = nullptr;
  EXPECT_EQ(rm_profile_check(profile.c_str(), nullptr, &summary), nullptr);
  const auto json = take(summary);
  EXPECT_NE(json.find("\"server\":\"127.0.0.1\""), std::string::npos) << json;
  EXPECT_NE(json.find("\"port\":9"), std::string::npos) << json;
  EXPECT_NE(json.find("\"routing\":\"listed\""), std::string::npos) << json;
  EXPECT_NE(json.find("\"services\":[\"video\"]"), std::string::npos) << json;
  EXPECT_NE(json.find("\"path\":\"streams\""), std::string::npos) << json;
  EXPECT_EQ(rm_profile_check(("data_path = \"packet\"\n" + profile).c_str(), nullptr, &summary), nullptr);
  EXPECT_NE(take(summary).find("\"path\":\"tunnel\""), std::string::npos);
}

TEST(AppleTunnel, KeptWaysReplaceTheProfilesOwn) {
  char* summary = nullptr;
  EXPECT_EQ(rm_profile_check(profile.c_str(), "[websocket]\nserver = \"b.test\"\n", &summary), nullptr);
  auto json = take(summary);
  EXPECT_NE(json.find("\"server\":\"b.test\""), std::string::npos) << json;
  EXPECT_NE(json.find("\"ways\":[\"websocket\"]"), std::string::npos) << json;
  EXPECT_EQ(json.find("\"offers\""), std::string::npos) << json;
  EXPECT_EQ(
      rm_profile_check(profile.c_str(),
                       "[websocket]\nserver = \"b.test\"\n[offers]\nstreams = true\neverything = false\n", &summary),
      nullptr);
  json = take(summary);
  EXPECT_NE(json.find("\"offers\":{\"streams\":true,\"everything\":false}"), std::string::npos) << json;
  // Unusable text changes nothing.
  EXPECT_EQ(rm_profile_check(profile.c_str(), "nonsense", &summary), nullptr);
  json = take(summary);
  EXPECT_NE(json.find("\"server\":\"127.0.0.1\""), std::string::npos) << json;
}

TEST(AppleTunnel, InvalidProfileNamesTheKey) {
  char* summary = nullptr;
  const auto error = take(rm_profile_check("[websocket]\nserver = \"x\"\n", nullptr, &summary));
  EXPECT_EQ(summary, nullptr);
  EXPECT_NE(error.find("\"token\""), std::string::npos) << error;
  EXPECT_NE(take(rm_profile_check("server = [", nullptr, nullptr)).find("line 1"), std::string::npos);
}

TEST(AppleTunnel, ImportLinkGivesTheProfile) {
  char* error = nullptr;
  const auto link = roommate::client::import_link::make(profile);
  EXPECT_EQ(take(rm_import_link_parse(link.c_str(), &error)), profile);
  EXPECT_EQ(error, nullptr);

  EXPECT_EQ(rm_import_link_parse("https://example.org", &error), nullptr);
  EXPECT_NE(take(error).find("roommate://import/"), std::string::npos);
}

TEST(AppleTunnel, StopBeforeRunEndsTheRun) {
  std::atomic<int> statuses{0};
  rm_callbacks cb{};
  cb.context = &statuses;
  cb.status = [](void* ctx, const char*) { ++*static_cast<std::atomic<int>*>(ctx); };
  const char* services[] = {"music"};
  rm_options options{RM_ROUTING_FULL, nullptr, nullptr, 1, services, 1, 0, RM_PATH_TUNNEL, 0};
  char* error = nullptr;
  rm_tunnel* t = rm_tunnel_create(profile.c_str(), &options, cb, &error);
  ASSERT_NE(t, nullptr) << take(error);
  rm_tunnel_stop(t);
  std::thread runner([t] { EXPECT_EQ(rm_tunnel_run(t), 0); });
  runner.join();
  // After the run: ignored, not a crash.
  const std::uint8_t packet[20] = {0x45};
  const rm_packet batch{packet, sizeof(packet)};
  rm_tunnel_inbound(t, &batch, 1);
  rm_tunnel_select(t, services, 1);
  rm_tunnel_network_changed(t);
  rm_tunnel_free(t);
}

TEST(AppleTunnel, AskingGivesUpAndLeavesTheNetworkAlone) {
  std::atomic<int> applied{0};
  rm_callbacks cb{};
  cb.context = &applied;
  cb.apply_network = [](void* ctx, const char*) { return ++*static_cast<std::atomic<int>*>(ctx); };
  rm_options options{};
  options.ask_seconds = 1;
  char* error = nullptr;
  rm_tunnel* t = rm_tunnel_create(profile.c_str(), &options, cb, &error);
  ASSERT_NE(t, nullptr) << take(error);
  const auto start = std::chrono::steady_clock::now();
  EXPECT_NE(rm_tunnel_run(t), 0);  // nothing listens on port 9
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds{5});
  EXPECT_EQ(applied, 0);
  rm_tunnel_free(t);
}

TEST(AppleTunnel, BadProfileGivesNoTunnel) {
  char* error = nullptr;
  EXPECT_EQ(rm_tunnel_create("port = 1\n", nullptr, rm_callbacks{}, &error), nullptr);
  EXPECT_FALSE(take(error).empty());
  EXPECT_NE(rm_tunnel_run(nullptr), 0);
  rm_tunnel_stop(nullptr);
  rm_tunnel_free(nullptr);
  EXPECT_STRNE(rm_error_text(100), "");
  const int login = static_cast<int>(roommate::core::Errc::auth_failed);
  EXPECT_NE(rm_error_is_login(login), 0);
  EXPECT_NE(std::string(rm_error_text(login)).find("new link"), std::string::npos);
}
