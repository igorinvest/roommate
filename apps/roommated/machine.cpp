#include "machine.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include "certificate.hpp"
#include "core/base/text.hpp"
#include "proc.hpp"
#include "procnet.hpp"
#include "web_server.hpp"

namespace roommated {

namespace {

using roommate::core::Ipv4;
using roommate::core::Ipv4Prefix;

// Ports commonly used for HTTPS besides 443, in the order they are tried.
constexpr std::array<std::uint16_t, 5> other_ports{8443, 2053, 2083, 2087, 2096};
constexpr const char* here = "127.0.0.1";

std::vector<std::string> sites_on(const std::string& owner) {
  if (owner == "nginx") {
    if (const auto dump = roommate::app::capture({"nginx", "-T"})) {
      if (auto names = nginx_sites(split_nginx_dump(*dump), https_port); !names.empty()) {
        return names;
      }
    }
  }
  if (owner == "caddy") {
    // Caddy keeps a certificate for every site it serves, in a folder with the site's name.
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& issuer : std::filesystem::directory_iterator(WebsiteSources{}.caddy, ec)) {
      std::error_code inner;
      for (const auto& d : std::filesystem::directory_iterator(issuer.path(), inner)) {
        names.push_back(d.path().filename().string());
      }
    }
    if (!names.empty()) {
      return names;
    }
  }
  // Any other web server: the first name in the certificate it shows when it is not asked for a site.
  const auto shown = roommate::server::probe_target(here, https_port, "", std::chrono::seconds(5));
  return shown && !shown->names.empty() ? std::vector<std::string>{shown->names.front()} : std::vector<std::string>{};
}

// The lines of the check that speak against the site, in one line.
std::string objections(const CoverVerdict& v) {
  std::string out;
  std::istringstream lines(v.report);
  for (std::string line; std::getline(lines, line);) {
    if (line.starts_with("WARN  ") || line.starts_with("FAIL  ")) {
      out += (out.empty() ? "" : "; ") + line.substr(6);
    }
  }
  return out;
}

}

std::vector<Ipv4Prefix> routes() {
  std::vector<Ipv4Prefix> out;
  std::ifstream in("/proc/net/route");
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    std::istringstream words(line);
    std::string iface, dest, gw, flags, refcnt, use, metric, mask;
    if (!(words >> iface >> dest >> gw >> flags >> refcnt >> use >> metric >> mask)) {
      continue;
    }
    const auto d = ntohl(static_cast<std::uint32_t>(std::strtoul(dest.c_str(), nullptr, 16)));
    const auto m = ntohl(static_cast<std::uint32_t>(std::strtoul(mask.c_str(), nullptr, 16)));
    const auto len = static_cast<std::uint8_t>(std::popcount(m));
    if (len != 0) {
      out.push_back({Ipv4{d}, len});
    }
  }
  return out;
}

std::vector<std::string> site_names(const std::vector<std::string>& names) {
  std::set<std::string> good;
  for (const auto& raw : names) {
    const auto n = roommate::core::ascii_lower(raw);
    const auto dot = n.rfind('.');
    const bool plain = std::all_of(n.begin(), n.end(), [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    });
    if (plain && dot != std::string::npos && dot > 0 && dot + 1 < n.size() && n[dot + 1] >= 'a') {
      good.insert(n);
    }
  }
  std::vector<std::string> out;
  for (const auto& n : good) {
    if (!n.starts_with("www.") || !good.contains(n.substr(4))) {
      out.push_back(n);
    }
  }
  return out;
}

Look this_machine() {
  return {
      .taken = [](std::uint16_t port, bool udp) { return roommate::app::port_taken({Ipv4{0}, port}, udp); },
      .owner = [](std::uint16_t port, bool udp) { return roommate::app::port_owner(port, udp); },
      .sites = sites_on,
      .check = [](const std::string& site) { return check_cover(here, https_port, site); },
  };
}

Machine decide(std::vector<Ipv4Prefix> networks, const Look& look) {
  Machine m;
  m.networks = std::move(networks);
  const bool tcp = look.taken(https_port, false);
  const bool udp = look.taken(https_port, true);
  if (!tcp && !udp) {
    return m;
  }
  m.owner = look.owner(https_port, !tcp);
  if (m.owner == "roommated") {
    // This server's own service, still running with a configuration that was lost.
    m.owner.clear();
    return m;
  }
  if (tcp) {
    std::vector<std::string> fit;
    const auto found = site_names(look.sites(m.owner));
    for (const auto& name : found) {
      const auto v = look.check(name);
      if (v.reached && v.warnings == 0) {
        fit.push_back(name);
      } else if (found.size() == 1) {
        m.why_not = objections(v);
      }
    }
    if (fit.size() == 1) {
      m.site = fit.front();
    } else {
      m.passed_over = fit.empty() ? found : fit;
    }
  }
  // REALITY needs TCP only; WebSocket and QUIC use the same number for TCP and UDP.
  for (const auto port : other_ports) {
    if (!look.taken(port, false) && (!m.site.empty() || !look.taken(port, true))) {
      m.port = port;
      break;
    }
  }
  return m;
}

}
