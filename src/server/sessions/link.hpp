#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/tunnel/tunnel.hpp"
#include "core/wire/auth.hpp"
#include "server/platform.hpp"

namespace roommate::server {

struct Session;

enum class ConnState : std::uint8_t { await_connect, await_auth, tunnel, closed };

// One connection of a client over WebSocket or REALITY, and how far it has signed in. Logins drives it; the
// front that accepted the connection says how to send over it and how to end it.
class Link {
public:
  virtual ~Link() = default;
  virtual void send_text(std::string_view json) = 0;
  virtual void end() = 0;
  virtual std::unique_ptr<core::Pipe> make_pipe() = 0;
  virtual void detach_pipe() = 0;
  virtual bool streams() const { return false; }
  // Whether this client can move to QUIC. REALITY clients cannot, so they get no offers.
  virtual bool can_use_quic() const { return true; }

  ConnState state = ConnState::await_connect;
  std::string token;
  core::auth::Nonce nonce{};
  std::optional<UserRecord> user;
  std::optional<core::auth::SessionId> resume;
  Session* session = nullptr;
};

}
