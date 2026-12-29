#pragma once

// Sockets on every system: the headers, and the few calls that differ on Windows.

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

#include <functional>

#include <uv.h>

namespace roommate::core {

using Socket = uv_os_sock_t;

inline constexpr Socket no_socket = static_cast<Socket>(-1);

// Called with a new socket before it connects, so that the system can keep it out of the tunnel.
using ProtectSocket = std::function<void(Socket)>;

// Programs that this one starts do not get the socket. no_socket if it fails.
Socket open_socket(int family, int type) noexcept;
void close_socket(Socket s) noexcept;

}
