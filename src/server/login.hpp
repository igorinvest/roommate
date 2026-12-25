#pragma once

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "server/shard.hpp"

namespace roommate::server {

enum class ConnState : std::uint8_t { await_connect, await_auth, tunnel, closed };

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

class Logins {
public:
  explicit Logins(Shard& shard) : shard_(shard) {}

  void on_text(Link& l, std::string_view text);
  void on_binary(Link& l, std::span<const std::uint8_t> data);
  void on_close(Link& l);
  // Takes the session away from its connection, if it has one, and ends that connection with
  // session_invalid. The caller then closes the session.
  void revoke(Session& s);

private:
  void send(Link& l, const core::proto::Message& m);
  void reject(Link& l);
  void connect(Link& l, core::proto::Message& msg);
  void authenticate(Link& l, core::proto::Message& msg);
  void control(Link& l, core::proto::Message& msg);

  Shard& shard_;
  std::map<Session*, Link*> owners_;
};

}
