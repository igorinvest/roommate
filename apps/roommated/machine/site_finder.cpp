#include "machine/site_finder.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string_view>
#include <thread>

#include "core/base/text.hpp"
#include "machine/machine.hpp"
#include "machine/ports.hpp"
#include "net_client.hpp"

namespace roommated {

namespace {

using roommate::core::Ipv4;
using roommate::core::Ipv4Prefix;

// Cloudflare and Fastly, from their published lists. Behind such an address are the sites of many others, and visitors
// without a key could open any of them through this server.
constexpr std::array<std::string_view, 34> shared_fronts = {
    "173.245.48.0/20",  "103.21.244.0/22", "103.22.200.0/22",  "103.31.4.0/22",    "141.101.64.0/18",
    "108.162.192.0/18", "190.93.240.0/20", "188.114.96.0/20",  "197.234.240.0/22", "198.41.128.0/17",
    "162.158.0.0/15",   "104.16.0.0/13",   "104.24.0.0/14",    "172.64.0.0/13",    "131.0.72.0/22",
    "23.235.32.0/20",   "43.249.72.0/22",  "103.244.50.0/24",  "103.245.222.0/23", "103.245.224.0/24",
    "104.156.80.0/20",  "140.248.64.0/18", "140.248.128.0/17", "146.75.0.0/17",    "151.101.0.0/16",
    "157.52.64.0/18",   "167.82.0.0/17",   "167.82.128.0/20",  "167.82.160.0/20",  "167.82.224.0/20",
    "172.111.64.0/18",  "185.31.16.0/22",  "199.27.72.0/21",   "199.232.0.0/16"};

constexpr std::array<std::string_view, 34> not_websites = {
    "mail",    "email",  "smtp", "imap",  "pop",          "pop3",       "mx",       "mx1",     "mx2",
    "webmail", "vpn",    "wg",   "panel", "cpanel",       "whm",        "plesk",    "admin",   "api",
    "ns",      "ns1",    "ns2",  "ftp",   "dev",          "test",       "stage",    "staging", "beta",
    "proxy",   "remote", "ssh",  "git",   "autodiscover", "autoconfig", "localhost"};

constexpr std::array<std::string_view, 12> dynamic_dns = {"duckdns.org",  "ddns.net",  "no-ip.org", "no-ip.com",
                                                          "hopto.org",    "zapto.org", "sytes.net", "dynv6.net",
                                                          "freeddns.org", "nip.io",    "sslip.io",  "traefik.me"};

bool in_domain(std::string_view name, std::string_view domain) {
  return name == domain ||
         (name.size() > domain.size() && name.ends_with(domain) && name[name.size() - domain.size() - 1] == '.');
}

std::string_view last_two_labels(std::string_view name) {
  const auto dot = name.rfind('.');
  if (dot == std::string_view::npos || dot == 0) {
    return name;
  }
  const auto before = name.rfind('.', dot - 1);
  return before == std::string_view::npos ? name : name.substr(before + 1);
}

// 203-0-113-7.provider.test and the like: every number of the address is in the name.
bool made_from(const std::string& name, Ipv4 at) {
  std::multiset<unsigned long> numbers;
  for (std::size_t i = 0; i < name.size();) {
    if (name[i] < '0' || name[i] > '9') {
      ++i;
      continue;
    }
    char* end = nullptr;
    numbers.insert(std::strtoul(name.c_str() + i, &end, 10));
    i = static_cast<std::size_t>(end - name.c_str());
  }
  for (const auto b : at.bytes()) {
    const auto it = numbers.find(b);
    if (it == numbers.end()) {
      return false;
    }
    numbers.erase(it);
  }
  return true;
}

bool behind_shared_front(Ipv4 a) {
  return std::any_of(shared_fronts.begin(), shared_fronts.end(), [&](std::string_view text) {
    const auto p = Ipv4Prefix::parse(text);
    return p && p->contains(a);
  });
}

sockaddr_in socket_address(Ipv4 a) {
  sockaddr_in s{};
  s.sin_family = AF_INET;
  s.sin_addr.s_addr = htonl(a.value);
  return s;
}

std::string name_in_dns(Ipv4 a) {
  const auto s = socket_address(a);
  std::array<char, NI_MAXHOST> host{};
  if (::getnameinfo(reinterpret_cast<const sockaddr*>(&s), sizeof s, host.data(), host.size(), nullptr, 0,
                    NI_NAMEREQD) != 0) {
    return {};
  }
  return roommate::core::ascii_lower(host.data());
}

std::vector<Ipv4> addresses_of(const std::string& name) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  std::vector<Ipv4> out;
  if (::getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0) {
    return out;
  }
  for (const auto* a = found; a != nullptr; a = a->ai_next) {
    out.push_back(Ipv4{ntohl(reinterpret_cast<const sockaddr_in*>(a->ai_addr)->sin_addr.s_addr)});
  }
  ::freeaddrinfo(found);
  return out;
}

// Many addresses have no name, and some DNS servers never say so: several at a time, and only for a while. The names
// only say which address to try first.
std::map<std::uint32_t, std::string> names_of(const std::vector<Ipv4>& addresses, const Neighbourhood& look) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  std::map<std::uint32_t, std::string> names;
  std::mutex lock;
  std::atomic<std::size_t> next{0};
  std::vector<std::jthread> workers;
  for (int i = 0; i < 16; ++i) {
    workers.emplace_back([&] {
      for (auto n = next++; n < addresses.size() && std::chrono::steady_clock::now() < end; n = next++) {
        if (auto name = look.host_name(addresses[n]); !name.empty()) {
          const std::lock_guard hold(lock);
          names[addresses[n].value] = std::move(name);
        }
      }
    });
  }
  workers.clear();
  return names;
}

// www.a.test and a.test are one site.
std::string_view without_www(std::string_view name) { return name.starts_with("www.") ? name.substr(4) : name; }

bool opens(const std::string& name) {
  std::string error;
  auto c = roommate::app::Connection::to_host(name, https_port, std::chrono::seconds(5), error);
  const roommate::app::TlsVerify verify{};
  if (!c.open() || !c.start_tls(name, &verify, error) ||
      !c.send("GET / HTTP/1.1\r\nHost: " + name +
              "\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
              "Chrome/143.0.0.0 Safari/537.36\r\nAccept: text/html,*/*\r\nConnection: close\r\n\r\n")) {
    return false;
  }
  std::string head;
  while (head.size() < 64 * 1024 && head.find("\r\n\r\n") == std::string::npos) {
    const auto more = c.read_some(4096);
    if (more.empty()) {
      break;
    }
    head += more;
  }
  return stays_on_site(head, name);
}

}

bool stays_on_site(std::string_view head, const std::string& name) {
  const auto status = head.starts_with("HTTP/1.") && head.size() > 12 ? head.substr(9, 3) : std::string_view{};
  if (status == "200") {
    return true;
  }
  if (status != "301" && status != "302" && status != "303" && status != "307" && status != "308") {
    return false;
  }
  const auto lower = roommate::core::ascii_lower(head.substr(0, head.find("\r\n\r\n")));
  const auto at = lower.find("\r\nlocation:");
  if (at == std::string::npos) {
    return false;
  }
  auto to = std::string_view(lower).substr(at + 11);
  to = roommate::core::trim(to.substr(0, to.find("\r\n")));
  if (to.starts_with("/") && !to.starts_with("//")) {
    return true;
  }
  constexpr std::string_view scheme = "https://";
  if (!to.starts_with(scheme)) {
    return false;
  }
  to.remove_prefix(scheme.size());
  return without_www(to.substr(0, to.find_first_of("/:?#"))) == without_www(name);
}

bool like_a_website(const std::string& name, Ipv4 at, const std::string& own_host) {
  if (site_names({name}).empty() || made_from(name, at)) {
    return false;
  }
  const auto first = std::string_view(name).substr(0, name.find('.'));
  if (std::find(not_websites.begin(), not_websites.end(), first) != not_websites.end()) {
    return false;
  }
  if (std::any_of(dynamic_dns.begin(), dynamic_dns.end(), [&](std::string_view d) { return in_domain(name, d); })) {
    return false;
  }
  return own_host.empty() || !in_domain(name, last_two_labels(own_host));
}

std::vector<std::string> find_sites(Ipv4Prefix area, Ipv4 self, const Neighbourhood& look) {
  area.len = std::max(area.len, widest_search);
  std::vector<Ipv4> todo;
  for (auto a = area.network().value;; ++a) {
    if (const Ipv4 at{a}; at != self && (a & 0xffu) != 0 && (a & 0xffu) != 0xffu && !behind_shared_front(at)) {
      todo.push_back(at);
    }
    if (a == area.last().value) {
      break;
    }
  }
  std::mt19937 random{std::random_device{}()};
  std::shuffle(todo.begin(), todo.end(), random);
  look.say("Looking up the names of " + std::to_string(todo.size()) + " addresses in DNS.");
  const auto own_host = look.host_name(self);
  const auto names = names_of(todo, look);
  const auto promising = [&](Ipv4 a) {
    const auto it = names.find(a.value);
    return it != names.end() && like_a_website(it->second, a, own_host);
  };
  std::stable_partition(todo.begin(), todo.end(), promising);

  std::vector<std::string> found;
  std::size_t asked = 0;
  for (const auto a : todo) {
    if (asked != 0) {
      look.wait();
      if (asked % 30 == 0) {
        look.say("Asked " + std::to_string(asked) + " of " + std::to_string(todo.size()) + " addresses, " +
                 std::to_string(found.size()) + " found.");
      }
    }
    ++asked;
    for (const auto& name : site_names(look.certificate_names(a))) {
      if (!like_a_website(name, a, own_host) || look.addresses(name) != std::vector<Ipv4>{a}) {
        continue;
      }
      // One site for each address: the others there have the same server, and it has been asked enough.
      const auto v = look.check(name);
      if (v.reached && v.warnings == 0 && look.front_page(name)) {
        look.say("Found " + name + ".");
        found.push_back(name);
      }
      break;
    }
    if (found.size() == enough_sites) {
      break;
    }
  }
  std::shuffle(found.begin(), found.end(), random);
  return found;
}

Neighbourhood real_neighbourhood() {
  return {
      .host_name = name_in_dns,
      .certificate_names =
          [](Ipv4 a) {
            const auto shown = roommate::server::probe_target(a.str(), https_port, "", std::chrono::seconds(1));
            return shown ? shown->names : std::vector<std::string>{};
          },
      .addresses = addresses_of,
      .check = [](const std::string& name) { return check_cover(name, https_port, name); },
      .front_page = opens,
      .wait = [] { std::this_thread::sleep_for(std::chrono::seconds(1)); },
      .say = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); },
  };
}

}
