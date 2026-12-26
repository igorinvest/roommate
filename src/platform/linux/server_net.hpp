#pragma once

#include "server/platform.hpp"

namespace roommate::platform::lnx {

class ServerNetSetup final : public server::NetSetup {
public:
  core::Result<int> open_tun(const server::TunRequest& req) override;
  void close_tun(int fd) override;
  bool ipv6() override;

private:
  bool tun_ipv6_ = false;
};

}
