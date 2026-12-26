#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/base/net.hpp"

// Everything about the ports clients connect to: which one to take, and which one each way in has.
namespace roommated {

struct DaemonConfig;

inline constexpr std::uint16_t https_port = 443;

// A program has the port, for TCP or UDP.
using PortTaken = std::function<bool(std::uint16_t, bool udp)>;
bool taken_here(std::uint16_t port, bool udp);

// The one place that chooses a port: 443, else the first free one of the others used for HTTPS. `udp_too`:
// the way in needs the same number for UDP. Empty: none is free.
std::optional<std::uint16_t> choose_port(bool udp_too, const PortTaken& taken);
// Chosen the same way, for one more way in: not 443, and none that the configuration already uses.
std::optional<std::uint16_t> second_port(const DaemonConfig& cfg, const PortTaken& taken = taken_here);

// Chosen the same way, for a relay on a server that has no HTTPS port of its own yet. `cfg` is without the relay.
std::optional<std::uint16_t> relay_port(const DaemonConfig& cfg, const PortTaken& taken = taken_here);

// The TCP port devices connect to for each way in. WebSocket's is the web server's when one is in front.
struct DevicePorts {
  std::optional<std::uint16_t> reality;
  std::optional<std::uint16_t> websocket;
  // The one links carry: REALITY's, else WebSocket's.
  std::uint16_t main() const { return reality ? *reality : websocket.value_or(https_port); }
};
DevicePorts device_ports(const DaemonConfig& cfg);

// A port this server itself takes clients on, and the setting that says so.
struct Listener {
  roommate::core::Endpoint at;
  bool udp = false;
  const char* way = "";
  const char* key = "";
};
std::vector<Listener> listeners(const DaemonConfig& cfg);
// The listeners another program is in the way of, in words for the operator.
std::vector<std::string> taken_ports(const DaemonConfig& cfg);

// What works but could be better, for the operator; empty when there is nothing.
std::string advice(const DaemonConfig& cfg);

}
