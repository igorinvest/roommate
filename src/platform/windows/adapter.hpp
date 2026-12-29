#pragma once

#include <memory>
#include <string>
#include <thread>

#include "client/platform.hpp"

namespace roommate::platform::win {

// The tunnel's network interface, made by Wintun (https://www.wintun.net). It exists while the client runs:
// Windows removes it when this process ends, however it ends.
class TunnelAdapter final : public client::PacketFlow {
public:
  TunnelAdapter();
  ~TunnelAdapter() override;

  core::Status start(unsigned mtu, Inbound inbound) override;
  void write(Packets packets) override;
  void stop() override;
  std::string name() const override;

private:
  struct Wintun;

  void read(const Inbound& inbound) const;

  std::unique_ptr<Wintun> wintun_;
  std::thread reader_;
};

}
