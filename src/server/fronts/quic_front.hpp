#pragma once

#include <memory>
#include <optional>

#include "core/base/errc.hpp"
#include "core/wire/proto.hpp"
#include "server/settings.hpp"
#include "server/shard.hpp"

namespace roommate::server {

class QuicFront {
public:
  QuicFront(Shard& shard, QuicSettings settings);
  bool reload_certificate();
  ~QuicFront();
  core::Status listen();
  std::optional<core::proto::UdpOffer> offer(const Session& s);
  void detach(Session& s);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}
