#pragma once

#include <uv.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/io/loop.hpp"

// Who asks, and what they may ask for. authority_linux.cpp and authority_windows.cpp have the two versions.

namespace roommate::service {

// The program at the other end of a connection, as the system tells it.
struct Peer {
  // The user: a number on Linux, a security identifier on Windows.
  std::string user;
  // Linux: the process, and when it started, because another one may get the same number later.
  std::int64_t process = 0;
  std::uint64_t started = 0;
  // Windows: the connection. The system says who is there for as long as it is open.
  void* pipe = nullptr;

  static std::optional<Peer> of(const uv_pipe_t& connection);
};

// Lets only the people this is for open the pipe or socket. False when that fails.
bool open_to_users(uv_pipe_t& listener);

enum class Right : std::uint8_t {
  use,         // see the state, connect, choose services: the person at the screen
  administer,  // decide where all traffic goes: with an administrator's consent
};

// Why a request was refused.
const char* refusal(Right right);

// Asks the system whether a program may do something. For an administrator's consent the system shows a window, which
// takes as long as the person needs. On Linux polkit does. On Windows only the app can: it gets a ticket (`tell`),
// and starts `roommate-service confirm TICKET` as an administrator, which sends the ticket back here.
class PermissionCheck {
public:
  using Answer = std::function<void(bool allowed)>;
  using Tell = std::function<void(const std::string& line)>;

  // The answer comes on the loop, never before this returns. Destroying the object ends the question; then no answer
  // comes. It may be destroyed in the answer.
  static std::unique_ptr<PermissionCheck> start(core::Loop& loop, const Peer& peer, Right right, const Tell& tell,
                                                Answer answer);
  // A ticket that came back. False when it is not one, or does not come from an administrator.
  static bool confirm(const Peer& peer, const std::string& ticket);

  ~PermissionCheck();
  PermissionCheck(const PermissionCheck&) = delete;
  PermissionCheck& operator=(const PermissionCheck&) = delete;

private:
  struct Question;

  PermissionCheck();

  std::shared_ptr<Answer> answer_;
  std::unique_ptr<Question> question_;
};

}
