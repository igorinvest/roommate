#include "platform/macos/client_net.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>

#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include "core/base/ranges.hpp"

namespace roommate::platform::mac {

using core::Errc;
using core::fail;

namespace {

constexpr std::array<Ipv6Prefix, 2> v6_halves = {Ipv6Prefix{{}, 1}, Ipv6Prefix{{0x80}, 1}};

std::string host_line(core::Ipv4 dst, const Gateway& gw) { return "hostroute " + dst.str() + ' ' + gateway_line(gw); }

std::vector<core::Ipv4Prefix> prefixes(const std::vector<core::capsule::IpRange>& routes) {
  std::vector<core::Ipv4Prefix> out;
  for (const auto& p : core::capsule::from_ip_ranges(routes).to_prefixes()) {
    if (p.len == 0) {
      out.push_back(core::Ipv4Prefix{core::Ipv4{0}, 1});
      out.push_back(core::Ipv4Prefix{core::Ipv4{0x80000000u}, 1});
    } else {
      out.push_back(p);
    }
  }
  return out;
}

bool full_tunnel(const std::vector<core::Ipv4Prefix>& ps) {
  const bool lo = std::find(ps.begin(), ps.end(), core::Ipv4Prefix{core::Ipv4{0}, 1}) != ps.end();
  const bool hi = std::find(ps.begin(), ps.end(), core::Ipv4Prefix{core::Ipv4{0x80000000u}, 1}) != ps.end();
  return lo && hi;
}

bool loopback(core::Ipv4 a) { return (a.value >> 24) == 127; }

}

void StateFile::add(const std::string& line) {
  std::filesystem::create_directories(path_.parent_path());
  std::ofstream f(path_, std::ios::app);
  f << line << '\n';
  f.flush();
  ::chmod(path_.c_str(), 0600);
}

void StateFile::remove(const std::string& line) {
  std::ifstream in(path_);
  std::vector<std::string> keep;
  for (std::string l; std::getline(in, l);) {
    if (l != line && !l.empty()) {
      keep.push_back(l);
    }
  }
  in.close();
  if (keep.empty()) {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
    return;
  }
  std::ofstream out(path_, std::ios::trunc);
  for (const auto& l : keep) {
    out << l << '\n';
  }
}

core::Status cleanup_from_state(const std::filesystem::path& state, const std::string& tag) {
  std::ifstream in(state);
  if (!in) {
    return {};
  }
  std::vector<std::string> lines;
  for (std::string l; std::getline(in, l);) {
    lines.push_back(l);
  }
  in.close();
  for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
    std::istringstream ls(*it);
    std::string kind;
    ls >> kind;
    if (kind == "hostroute") {
      std::string dst, gw, idx;
      ls >> dst >> gw >> idx;
      auto d = core::Ipv4::parse(dst);
      auto g = parse_gateway(gw, idx);
      if (d && g) {
        (void)route_del(core::Ipv4Prefix{*d, 32}, *g);
      }
    } else if (kind == "reject6") {
      for (const auto& p : v6_halves) {
        (void)route_reject6(p, false);
      }
    } else if (kind == "dns") {
      std::string backup;
      ls >> backup;
      DnsOverride::restore(tag, backup);
    }
  }
  std::error_code ec;
  std::filesystem::remove(state, ec);
  return {};
}

core::Result<int> ClientPacketIO::open(unsigned) {
  auto t = open_utun();
  if (!t) {
    return fail(t.error());
  }
  fd_ = t->fd;
  name_ = t->name;
  return fd_;
}

void ClientPacketIO::close() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

long ClientPacketIO::read(int fd, std::span<std::uint8_t> out) {
  std::uint32_t family = 0;
  iovec iov[2] = {{&family, sizeof(family)}, {out.data(), out.size()}};
  const auto n = ::readv(fd, iov, 2);
  if (n <= 0) {
    return n;
  }
  return n < static_cast<long>(sizeof(family)) ? 0 : n - static_cast<long>(sizeof(family));
}

bool ClientPacketIO::write(int fd, std::span<const std::uint8_t> packet) {
  if (packet.empty()) {
    return false;
  }
  std::uint32_t family = htonl((packet[0] >> 4) == 6 ? AF_INET6 : AF_INET);
  iovec iov[2] = {{&family, sizeof(family)}, {const_cast<std::uint8_t*>(packet.data()), packet.size()}};
  return ::writev(fd, iov, 2) == static_cast<long>(sizeof(family) + packet.size());
}

ClientNetwork::ClientNetwork(std::shared_ptr<StateFile> state, std::string tag)
    : state_(std::move(state)), tag_(std::move(tag)) {}

ClientNetwork::~ClientNetwork() { revert(); }

core::Status ClientNetwork::apply(const std::string& ifname, const client::TunnelConfig& cfg) {
  ifname_ = ifname;
  if (auto s = configure_utun(ifname, cfg.address, cfg.mtu); !s) {
    return s;
  }
  applied_.clear();
  if (auto s = set_routes(ifname, cfg.routes); !s) {
    return s;
  }
  if (!cfg.dns.empty()) {
    const std::string backup = state_->path().parent_path() / "dns.plist";
    state_->add("dns " + backup);
    dns_ = std::make_unique<DnsOverride>(tag_, backup);
    if (auto s = dns_->apply(cfg.dns); !s) {
      return s;
    }
  }
  return {};
}

core::Status ClientNetwork::set_routes(const std::string& ifname, const std::vector<core::capsule::IpRange>& routes) {
  const auto next = prefixes(routes);
  const Gateway via{std::nullopt, if_nametoindex(ifname.c_str())};
  if (via.ifindex == 0) {
    return fail(Errc::io);
  }
  for (const auto& p : applied_) {
    if (std::find(next.begin(), next.end(), p) == next.end()) {
      (void)route_del(p, via);
    }
  }
  for (const auto& p : next) {
    if (std::find(applied_.begin(), applied_.end(), p) == applied_.end()) {
      if (auto s = route_add(p, via); !s) {
        return s;
      }
    }
  }
  applied_ = next;
  const bool want6 = full_tunnel(next);
  if (want6 && !reject6_) {
    state_->add("reject6");
    reject6_ = true;
    for (const auto& p : v6_halves) {
      if (auto s = route_reject6(p, true); !s) {
        return s;
      }
    }
  } else if (!want6 && reject6_) {
    for (const auto& p : v6_halves) {
      (void)route_reject6(p, false);
    }
    state_->remove("reject6");
    reject6_ = false;
  }
  return {};
}

core::Status ClientNetwork::update_routes(const std::string& ifname,
                                          const std::vector<core::capsule::IpRange>& routes) {
  return set_routes(ifname, routes);
}

std::vector<core::Ipv4> ClientNetwork::system_dns() {
  return dns_ ? dns_->original_servers() : DnsOverride::system_servers(tag_);
}

void ClientNetwork::revert() {
  if (dns_) {
    dns_->revert();
    state_->remove("dns " + (state_->path().parent_path() / "dns.plist").string());
    dns_.reset();
  }
  if (reject6_) {
    for (const auto& p : v6_halves) {
      (void)route_reject6(p, false);
    }
    state_->remove("reject6");
    reject6_ = false;
  }
  applied_.clear();
}

core::Status ClientProtect::add(core::Ipv4 server, const Gateway& gw) {
  state_->add(host_line(server, gw));
  if (auto s = route_add(core::Ipv4Prefix{server, 32}, gw); !s) {
    state_->remove(host_line(server, gw));
    return s;
  }
  routes_.emplace_back(server, gw);
  return {};
}

core::Status ClientProtect::protect_endpoint(core::Ipv4 server) {
  if (loopback(server)) {
    return {};
  }
  auto gw = route_get(server, false);
  if (!gw) {
    return fail(gw.error());
  }
  return add(server, *gw);
}

core::Status ClientProtect::reprotect(core::Ipv4 server) {
  release();
  if (loopback(server)) {
    return {};
  }
  auto gw = route_get(core::Ipv4{0}, true);
  if (!gw) {
    return fail(gw.error());
  }
  return add(server, *gw);
}

void ClientProtect::release() {
  for (auto it = routes_.rbegin(); it != routes_.rend(); ++it) {
    (void)route_del(core::Ipv4Prefix{it->first, 32}, it->second);
    state_->remove(host_line(it->first, it->second));
  }
  routes_.clear();
}

ClientNetWatch::~ClientNetWatch() { stop(); }

core::Status ClientNetWatch::start(core::Loop& loop, std::function<void()> on_change) {
  stop();
  fd_ = ::socket(PF_ROUTE, SOCK_RAW, AF_INET);
  if (fd_ < 0) {
    return fail(Errc::socket);
  }
  on_change_ = std::move(on_change);
  debounce_ = std::make_unique<core::Timer>(loop);
  poll_ = new uv_poll_t{};
  poll_->data = this;
  uv_poll_init(loop.native(), poll_, fd_);
  uv_poll_start(poll_, UV_READABLE, [](uv_poll_t* p, int st, int) {
    if (st >= 0) {
      static_cast<ClientNetWatch*>(p->data)->on_readable();
    }
  });
  return {};
}

void ClientNetWatch::on_readable() {
  std::array<std::uint8_t, 4096> buf{};
  const auto n = ::recv(fd_, buf.data(), buf.size(), MSG_DONTWAIT);
  if (n < static_cast<long>(sizeof(rt_msghdr))) {
    return;
  }
  const auto* h = reinterpret_cast<const rt_msghdr*>(buf.data());
  if (h->rtm_pid == ::getpid() || (h->rtm_type != RTM_ADD && h->rtm_type != RTM_DELETE && h->rtm_type != RTM_CHANGE)) {
    return;
  }
  if ((h->rtm_addrs & RTA_DST) == 0) {
    return;
  }
  const auto* dst = reinterpret_cast<const sockaddr_in*>(buf.data() + sizeof(rt_msghdr));
  if (dst->sin_family != AF_INET || dst->sin_addr.s_addr != 0 || (h->rtm_flags & RTF_HOST) != 0) {
    return;
  }
  if (debounce_) {
    debounce_->start(std::chrono::milliseconds{300}, [this] {
      if (on_change_) {
        on_change_();
      }
    });
  }
}

void ClientNetWatch::stop() {
  if (poll_ != nullptr) {
    uv_poll_stop(poll_);
    uv_close(reinterpret_cast<uv_handle_t*>(poll_), [](uv_handle_t* h) { delete reinterpret_cast<uv_poll_t*>(h); });
    poll_ = nullptr;
  }
  debounce_.reset();
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

}
