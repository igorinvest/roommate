#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/base/net.hpp"
#include "cover_check.hpp"

namespace roommated {

inline constexpr std::uint16_t https_port = 443;

// What `roommated setup` found on the machine and what it decides from it. It only looks: no program or
// file is changed.
struct Machine {
  // The networks this machine has routes to.
  std::vector<roommate::core::Ipv4Prefix> networks;
  // The port devices connect to: 443, or another when a program has it.
  std::uint16_t port = https_port;
  // The program that has port 443, or empty when the port is free or its owner is not known.
  std::string owner;
  // The website on port 443 that REALITY can show, when there is exactly one.
  std::string site;
  // Websites found there that were not chosen, and why: several, or not suited to REALITY.
  std::vector<std::string> passed_over;
  std::string why_not;
};

// How the machine is looked at, so that the decision can be tested without one.
struct Look {
  // The port is in use, for TCP or UDP.
  std::function<bool(std::uint16_t, bool udp)> taken;
  std::function<std::string(std::uint16_t, bool udp)> owner;
  // The names of the HTTPS websites on port 443.
  std::function<std::vector<std::string>(const std::string& owner)> sites;
  std::function<CoverVerdict(const std::string& site)> check;
};
Look this_machine();

// Port 443 when it is free. Otherwise the website there, with REALITY on another port in front of it; or,
// without one suitable site, just another port.
Machine decide(std::vector<roommate::core::Ipv4Prefix> networks, const Look& look);

// The networks this machine has routes to.
std::vector<roommate::core::Ipv4Prefix> routes();

// `names` without the ones that cannot be a website's own name (wildcards, "_", addresses), without
// repeats, and with www.a.test only where a.test is missing.
std::vector<std::string> site_names(const std::vector<std::string>& names);

}
