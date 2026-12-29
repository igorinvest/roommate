#include <gtest/gtest.h>

#include "client/client.hpp"

namespace {

using namespace roommate::client;
namespace core = roommate::core;

struct NoFlow : PacketFlow {
  core::Status start(unsigned, Inbound) override { return core::fail(core::Errc::unsupported); }
  void write(Packets) override {}
  void stop() override {}
  std::string name() const override { return "none"; }
};

struct NoSettings : NetworkSettings {
  core::Status apply(const std::string&, const TunnelConfig&) override { return core::fail(core::Errc::unsupported); }
  void revert() override {}
};

struct AnyWay : SocketProtect {
  core::Status protect_endpoint(core::Ipv4) override { return {}; }
  void release() override {}
};

struct NoWay : SocketProtect {
  core::Status protect_endpoint(core::Ipv4) override { return core::fail(core::Errc::io); }
  void release() override {}
};

}

TEST(Client, CallsAfterTheEndDoNothing) {
  ClientSettings settings;
  settings.server = "127.0.0.1";
  settings.token = "abcdefghijklmnopqrstuvwxyz012345";
  settings.secret.resize(32);
  Platform platform;
  platform.flow = std::make_shared<NoFlow>();
  platform.network = std::make_shared<NoSettings>();
  platform.protect = std::make_shared<NoWay>();
  auto client = Client::create(settings, platform, {});
  ASSERT_TRUE(client);
  EXPECT_EQ((*client)->run(), core::Status(core::fail(core::Errc::io)));
  (*client)->stop();
  (*client)->woke();
  (*client)->select({"one"});
  client->reset();
}

// The network often changes right after the connection is lost: the client waits to try again, and nothing is open.
TEST(Client, NetworkChangeWhileWaitingToReconnectTriesAgain) {
  ClientSettings settings;
  settings.server = "127.0.0.1";
  settings.port = 1;  // nothing listens there
  settings.token = "abcdefghijklmnopqrstuvwxyz012345";
  settings.secret.resize(32);
  settings.time_limit_s = 2;
  Platform platform;
  platform.flow = std::make_shared<NoFlow>();
  platform.network = std::make_shared<NoSettings>();
  platform.protect = std::make_shared<AnyWay>();
  std::unique_ptr<Client> client;
  int tries = 0;
  ClientCallbacks callbacks;
  callbacks.on_status = [&](const StatusInfo& s) {
    if (s.state == ClientState::connecting && ++tries == 2) {
      client->stop();
    } else if (s.state == ClientState::reconnecting && tries == 1) {
      client->woke();
    }
  };
  auto made = Client::create(settings, platform, callbacks);
  ASSERT_TRUE(made);
  client = std::move(*made);
  (void)client->run();
  EXPECT_EQ(tries, 2);
}
