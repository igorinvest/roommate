#include "procnet.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "proc.hpp"

namespace roommate::app {

namespace {

constexpr const char* udp_unconnected = "07";

void ports_in(const char* file, const char* state, std::vector<std::uint16_t>& out) {
  std::ifstream in(file);
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    std::istringstream words(line);
    std::string slot, local, remote, st;
    words >> slot >> local >> remote >> st;
    const auto colon = local.rfind(':');
    if (colon == std::string::npos || st != state) {
      continue;
    }
    const auto port = static_cast<std::uint16_t>(std::strtoul(local.c_str() + colon + 1, nullptr, 16));
    if (std::find(out.begin(), out.end(), port) == out.end()) {
      out.push_back(port);
    }
  }
}

std::vector<std::uint16_t> ports(const char* v4, const char* v6, const char* state) {
  std::vector<std::uint16_t> out;
  ports_in(v4, state, out);
  ports_in(v6, state, out);
  return out;
}

}

bool udp_bound(std::uint16_t port) {
  const auto all = ports("/proc/net/udp", "/proc/net/udp6", udp_unconnected);
  return std::find(all.begin(), all.end(), port) != all.end();
}

bool port_taken(core::Endpoint at, bool udp) {
  const int fd = ::socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
  if (fd < 0) {
    return false;
  }
  // Connections that just ended do not count; for UDP the option would let two programs share the port.
  const int on = 1;
  if (!udp) {
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  }
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(at.port);
  a.sin_addr.s_addr = htonl(at.addr.value);
  const bool taken = ::bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0 && errno == EADDRINUSE;
  ::close(fd);
  return taken;
}

// "LISTEN 0 4096 127.0.0.1:8443 0.0.0.0:* users:(("caddy",pid=1,fd=3))" for each socket.
std::string port_owner(std::uint16_t port, bool udp) {
  const auto out = capture({"ss", udp ? "-lunpH" : "-ltnpH", "sport", "=", ":" + std::to_string(port)});
  const auto at = out ? out->find("((\"") : std::string::npos;
  if (at == std::string::npos) {
    return {};
  }
  const auto end = out->find('"', at + 3);
  return end == std::string::npos ? std::string() : out->substr(at + 3, end - at - 3);
}

}
