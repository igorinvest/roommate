#pragma once

#include <memory>

#include "server/sessions/session.hpp"

namespace roommate::server {

class ServerCore;

// Which connection carries each session's traffic: the one it signed in over, or QUIC. The decisions are
// those of core::transport; this class carries them out.
class TransportSwitch {
public:
  explicit TransportSwitch(ServerCore& server) : server_(server) {}

  void attach(Session& s, std::unique_ptr<core::Pipe> pipe, SendMessage control, bool resumed, bool can_use_quic);
  // The connection is gone. The session waits for the device to come back, and is closed if it does not.
  void detach(Session& s);
  void on_event(Session& s, core::transport::TransportEvent e);

private:
  core::transport::TransportConfig config(bool can_use_quic) const;
  void apply(Session& s, const core::transport::Actions& a);
  void wake_at(Session& s, std::optional<std::chrono::milliseconds> when);
  void close_unless_back(const core::auth::SessionId& id);

  ServerCore& server_;
};

}
