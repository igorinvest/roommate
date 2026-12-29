#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/base/net.hpp"
#include "machine/cover_check.hpp"

namespace roommated {

// How the finder looks around, so that its rules can be tested without a network.
struct Neighbourhood {
  // The name DNS gives an address, or empty. Called from several threads.
  std::function<std::string(roommate::core::Ipv4)> host_name;
  // The names in the certificate shown on port 443 to a visitor who names no site. One connection.
  std::function<std::vector<std::string>(roommate::core::Ipv4)> certificate_names;
  std::function<std::vector<roommate::core::Ipv4>(const std::string& name)> addresses;
  std::function<CoverVerdict(const std::string& name)> check;
  // The site's front page opens and stays on this site.
  std::function<bool(const std::string& name)> front_page;
  // Called between two addresses.
  std::function<void()> wait;
  std::function<void(const std::string& line)> say;
};
Neighbourhood real_neighbourhood();

inline constexpr std::size_t enough_sites = 3;
inline constexpr std::uint8_t widest_search = 24;

// Whether a name could be a public website's: not mail, a control panel, a name of the provider's that is made from
// the address, or dynamic DNS. `own_host`: this server's name in DNS, whose domain is the provider's.
bool like_a_website(const std::string& name, roommate::core::Ipv4 at, const std::string& own_host);

// `head`: the start of the front page's answer. True for a page, or for a redirect within the same site.
bool stays_on_site(std::string_view head, const std::string& name);

// Websites next to `self` that REALITY can show, in random order, at most `enough_sites`. It connects to one address at
// a time and to each once; only one whose certificate names a site that lives there is looked at more closely. `area`
// is never wider than /24.
std::vector<std::string> find_sites(roommate::core::Ipv4Prefix area, roommate::core::Ipv4 self,
                                    const Neighbourhood& look);

}
