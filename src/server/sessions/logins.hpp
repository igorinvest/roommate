#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string_view>

#include "core/wire/proto.hpp"
#include "server/sessions/link.hpp"

namespace roommate::server {

class ServerCore;

// Logged as a code.
enum class LoginFailure : std::uint8_t { token = 1, proof = 2, relay_key = 3 };

class Logins {
public:
  explicit Logins(ServerCore& server) : server_(server) {}

  void on_text(Link& l, std::string_view text);
  void on_binary(Link& l, std::span<const std::uint8_t> data);
  void on_close(Link& l);
  // Takes the session away from its connection, if it has one, and ends that connection with
  // session_invalid. The caller then closes the session.
  void revoke(Session& s);

private:
  void send(Link& l, const core::proto::Message& m);
  void reject(Link& l);
  void end(Link& l, core::proto::ErrorCode why);
  void login_failed(Link& l, LoginFailure why);
  void connect(Link& l, core::proto::Message& msg);
  void authenticate(Link& l, core::proto::Message& msg);
  // The device came back over a new connection: the old one, if it is still open, ends.
  void take_over(Link& l, Session& s);
  void start(Link& l, Session& s, bool resumed);
  void control(Link& l, core::proto::Message& msg);

  ServerCore& server_;
  std::map<Session*, Link*> owners_;
};

}
