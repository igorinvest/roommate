#include "machine/ports.hpp"

#include <algorithm>
#include <array>

#include "config/config.hpp"
#include "procnet.hpp"

namespace roommated {

namespace {

// Ports commonly used for HTTPS, in the order they are tried.
constexpr std::array<std::uint16_t, 6> https_ports{https_port, 8443, 2053, 2083, 2087, 2096};

}

bool taken_here(std::uint16_t port, bool udp) {
  return roommate::app::port_taken({roommate::core::Ipv4{0}, port}, udp);
}

std::optional<std::uint16_t> choose_port(bool udp_too, const PortTaken& taken) {
  for (const auto port : https_ports) {
    if (!taken(port, false) && !(udp_too && taken(port, true))) {
      return port;
    }
  }
  return std::nullopt;
}

std::optional<std::uint16_t> second_port(const DaemonConfig& cfg, const PortTaken& taken) {
  const auto ours = listeners(cfg);
  return choose_port(true, [&](std::uint16_t port, bool udp) {
    return port == https_port || taken(port, udp) ||
           std::any_of(ours.begin(), ours.end(), [&](const Listener& l) { return l.at.port == port; });
  });
}

DevicePorts device_ports(const DaemonConfig& cfg) {
  DevicePorts out;
  if (const auto& r = cfg.server.reality) {
    out.reality = r->listen.port;
  }
  if (const auto& w = cfg.server.websocket) {
    out.websocket = w->tls ? w->listen.port : https_port;
  }
  return out;
}

std::optional<std::uint16_t> relay_port(const DaemonConfig& cfg, const PortTaken& taken) {
  const auto ours = listeners(cfg);
  return choose_port(false, [&](std::uint16_t port, bool udp) {
    return taken(port, udp) ||
           std::any_of(ours.begin(), ours.end(), [&](const Listener& l) { return !l.udp && l.at.port == port; });
  });
}

std::vector<Listener> listeners(const DaemonConfig& cfg) {
  const auto& s = cfg.server;
  std::vector<Listener> out;
  if (s.reality) {
    out.push_back({s.reality->listen, false, "REALITY", "reality.listen"});
  }
  if (s.websocket && s.websocket->tls) {
    out.push_back({s.websocket->listen, false, "WebSocket", "websocket.address"});
  }
  if (s.relay && !(s.websocket && s.websocket->tls)) {
    out.push_back({s.relay->listen, false, "the relay", "websocket.address"});
  }
  if (s.quic) {
    out.push_back({s.quic->listen, true, "QUIC", "quic.listen"});
  }
  return out;
}

std::vector<std::string> taken_ports(const DaemonConfig& cfg) {
  std::vector<std::string> out;
  for (const auto& l : listeners(cfg)) {
    if (!roommate::app::port_taken(l.at, l.udp)) {
      continue;
    }
    const auto owner = roommate::app::port_owner(l.at.port, l.udp);
    if (owner == "roommated") {
      continue;
    }
    out.push_back(std::string(l.udp ? "UDP" : "TCP") + " port " + std::to_string(l.at.port) + " is used by " +
                  (owner.empty() ? "another program" : owner) + ", and " + l.way +
                  " needs it: stop that program, or change " + l.key);
  }
  return out;
}

std::string advice(const DaemonConfig& cfg) {
  std::string out;
  const auto add = [&out](const std::string& s) { out += (out.empty() ? "" : " ") + s; };
  const auto& s = cfg.server;
  if (const auto port = device_ports(cfg).main(); port != https_port) {
    add("Devices connect on port " + std::to_string(port) +
        ". Some networks allow only port 443, so use 443 if you can: whatever has it now must move first.");
  }
  if (s.reality && s.websocket && s.websocket->tls) {
    add("WebSocket on port " + std::to_string(s.websocket->listen.port) +
        " does not show that website. Turn it off if nobody needs it.");
  }
  return out;
}

}
