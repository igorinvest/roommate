#pragma once

#include <cstdint>
#include <string>

namespace roommate::client {

// Why the connection to the server ended. `upgrade_failed`: whatever answered did not open the
// WebSocket, usually the website in front of Roommate. `refused` and
// those after it: Roommate itself said no.
enum class WsClose : std::uint8_t {
  none,
  connect_failed,
  tls_failed,
  upgrade_failed,
  protocol,
  remote,
  local,
  io,
  refused,
  too_many_devices,
  server_full
};

// Words for the person using the client: what happened and what to do. `detail` is an HTTP status for
// upgrade_failed and refused. Empty when there is nothing to tell (closed by this device).
std::string close_text(WsClose why, int detail);

}
