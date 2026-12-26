#pragma once

#include <string>

namespace roommate::server {

class ServerCore;

// Sets what accepted connections inherit from a listening TCP socket: the congestion control, because BBR keeps
// speed up on lossy paths, and a small limit on unsent bytes, so that they wait in the HTTP/2 session, where the
// tunnel goes first. `congestion` empty: the system's.
void set_listener_options(ServerCore& server, int fd, const std::string& congestion);

}
