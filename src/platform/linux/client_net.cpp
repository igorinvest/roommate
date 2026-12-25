#include "platform/linux/client_net.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>

#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace roommate::platform::lnx {

using core::Errc;
using core::fail;

namespace {

constexpr const char* resolv_conf = "/etc/resolv.conf";

std::string route_line(core::Ipv4 dst, const RouteInfo& via) {
  return "hostroute " + dst.str() + ' ' + (via.gateway ? via.gateway->str() : std::string("-")) + ' ' +
         std::to_string(via.oif);
}

bool run(const std::vector<std::string>& argv) {
  pid_t pid = fork();
  if (pid < 0) {
    return false;
  }
  if (pid == 0) {
    std::vector<char*> args;
    for (const auto& a : argv) {
      args.push_back(const_cast<char*>(a.c_str()));
    }
    args.push_back(nullptr);
    int devnull = ::open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
      dup2(devnull, 1);
      dup2(devnull, 2);
    }
    execvp(args[0], args.data());
    _exit(127);
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool resolved_active() {
  std::error_code ec;
  auto target = std::filesystem::read_symlink(resolv_conf, ec);
  if (ec || target.string().find("systemd/resolve") == std::string::npos) {
    return false;
  }
  std::ifstream in(resolv_conf);
  std::string line;
  while (std::getline(in, line)) {
    if (line.starts_with("nameserver") && line.find("127.0.0.53") != std::string::npos) {
      return true;
    }
  }
  return false;
}

}

static std::vector<core::Ipv4> nameservers(const std::filesystem::path& path) {
  std::vector<core::Ipv4> out;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream words(line);
    std::string key, value;
    if (words >> key >> value && key == "nameserver") {
      if (auto ip = core::Ipv4::parse(value); ip && ip->value != 0x7f000035u) {
        out.push_back(*ip);
      }
    }
  }
  return out;
}

static std::string resolv_text(const std::vector<core::Ipv4>& dns) {
  std::string out;
  for (auto d : dns) {
    out += "nameserver " + d.str() + '\n';
  }
  return out;
}

std::vector<core::Ipv4> ClientNetwork::system_dns() {
  if (!resolv_backup_.empty()) {
    return nameservers(resolv_backup_);
  }
  if (!resolved_active()) {
    return nameservers(resolv_conf);
  }
  // systemd-resolved lists the servers of every link, the tunnel's among them.
  auto out = nameservers("/run/systemd/resolve/resolv.conf");
  if (!resolved_link_.empty()) {
    std::erase_if(out, [this](core::Ipv4 ip) { return std::find(own_dns_.begin(), own_dns_.end(), ip) != own_dns_.end(); });
  }
  return out;
}

core::Status ClientNetwork::network_changed() {
  if (resolv_backup_.empty()) {
    return {};  // with systemd-resolved the tunnel's link keeps its own setting
  }
  std::ifstream in(resolv_conf);
  const std::string now((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (now == resolv_text(own_dns_)) {
    return {};
  }
  // The new network wrote its resolvers here: they are what revert() must bring back.
  std::error_code ec;
  std::filesystem::copy_file(resolv_conf, resolv_backup_, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    return fail(Errc::io);
  }
  std::ofstream out(resolv_conf, std::ios::trunc);
  out << resolv_text(own_dns_);
  out.flush();
  return out ? core::Status{} : fail(Errc::io);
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

core::Status cleanup_from_state(const std::filesystem::path& state) {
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
      std::string dst, gw;
      int oif = 0;
      ls >> dst >> gw >> oif;
      RouteInfo via;
      via.gateway = core::Ipv4::parse(gw);
      via.oif = oif;
      if (auto d = core::Ipv4::parse(dst)) {
        (void)del_route_via(core::Ipv4Prefix{*d, 32}, via);
      }
    } else if (kind == "ipv6") {
      (void)block_ipv6(false);
    } else if (kind == "resolv") {
      std::string backup;
      ls >> backup;
      std::error_code ec;
      std::filesystem::copy_file(backup, resolv_conf, std::filesystem::copy_options::overwrite_existing, ec);
      std::filesystem::remove(backup, ec);
    } else if (kind == "resolved") {
      std::string link;
      ls >> link;
      run({"resolvectl", "revert", link});
    }
  }
  std::error_code ec;
  std::filesystem::remove(state, ec);
  return {};
}

std::vector<core::Ipv4Prefix> ranges_to_prefixes(const std::vector<core::capsule::IpRange>& ranges) {
  std::vector<core::Ipv4Prefix> out;
  for (const auto& r : ranges) {
    if (r.start.version != 4 || r.protocol != 0) {
      continue;
    }
    std::uint64_t lo = r.start.as_v4().value;
    const std::uint64_t hi = r.end.as_v4().value;
    while (lo <= hi) {
      std::uint8_t len = 32;
      while (len > 0) {
        const std::uint64_t size = std::uint64_t{1} << (32 - (len - 1));
        if ((lo & (size - 1)) != 0 || lo + size - 1 > hi) {
          break;
        }
        --len;
      }
      if (len == 0) {
        out.push_back(core::Ipv4Prefix{core::Ipv4{0}, 1});
        out.push_back(core::Ipv4Prefix{core::Ipv4{0x80000000u}, 1});
      } else {
        out.push_back(core::Ipv4Prefix{core::Ipv4{static_cast<std::uint32_t>(lo)}, len});
      }
      lo += std::uint64_t{1} << (32 - len);
    }
  }
  return out;
}

core::Result<int> ClientPacketIO::open(unsigned mtu) {
  auto t = open_tun(name_);
  if (!t) {
    return fail(t.error());
  }
  fd_ = t->fd;
  actual_ = t->name;
  return fd_;
}

void ClientPacketIO::close() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

core::Status ClientNetwork::apply(const std::string& ifname, const client::TunnelConfig& cfg) {
  if (auto s = configure_link(ifname, core::Ipv4Prefix{cfg.address, cfg.prefix_len}, cfg.mtu); !s) {
    return s;
  }
  applied_.clear();
  if (auto s = set_routes(ifname, ranges_to_prefixes(cfg.routes)); !s) {
    return s;
  }
  if (!cfg.dns.empty()) {
    return apply_dns(ifname, cfg.dns);
  }
  return {};
}

core::Status ClientNetwork::apply_dns(const std::string& ifname, const std::vector<core::Ipv4>& dns) {
  own_dns_ = dns;
  if (resolved_active()) {
    state_->add("resolved " + ifname);
    std::vector<std::string> args = {"resolvectl", "dns", ifname};
    for (auto d : dns) {
      args.push_back(d.str());
    }
    if (!run(args) || !run({"resolvectl", "domain", ifname, "~."}) ||
        !run({"resolvectl", "default-route", ifname, "true"})) {
      return fail(Errc::io);
    }
    resolved_link_ = ifname;
    return {};
  }
  const std::string backup = state_->path().parent_path() / "resolv.conf.backup";
  std::error_code ec;
  std::filesystem::copy_file(resolv_conf, backup, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    return fail(Errc::io);
  }
  state_->add("resolv " + backup);
  resolv_backup_ = backup;
  std::ofstream out(resolv_conf, std::ios::trunc);
  out << resolv_text(dns);
  out.flush();
  return out ? core::Status{} : fail(Errc::io);
}

core::Status ClientNetwork::update_routes(const std::string& ifname,
                                          const std::vector<core::capsule::IpRange>& routes) {
  return set_routes(ifname, ranges_to_prefixes(routes));
}

core::Status ClientNetwork::set_routes(const std::string& ifname, std::vector<core::Ipv4Prefix> next) {
  for (const auto& p : applied_) {
    if (std::find(next.begin(), next.end(), p) == next.end()) {
      (void)del_route(ifname, p);
    }
  }
  for (const auto& p : next) {
    if (std::find(applied_.begin(), applied_.end(), p) == applied_.end()) {
      if (auto st = add_route(ifname, p); !st) {
        return st;
      }
    }
  }
  applied_ = std::move(next);
  const auto has = [this](std::uint32_t net) {
    return std::find(applied_.begin(), applied_.end(), core::Ipv4Prefix{core::Ipv4{net}, 1}) != applied_.end();
  };
  const bool everything = has(0) && has(0x80000000u);
  if (everything && !ipv6_blocked_) {
    state_->add("ipv6");
    ipv6_blocked_ = true;
    return block_ipv6(true);
  }
  if (!everything && ipv6_blocked_) {
    if (auto s = block_ipv6(false); !s) {
      return s;
    }
    state_->remove("ipv6");
    ipv6_blocked_ = false;
  }
  return {};
}

void ClientNetwork::revert() {
  applied_.clear();
  if (ipv6_blocked_) {
    (void)block_ipv6(false);
    state_->remove("ipv6");
    ipv6_blocked_ = false;
  }
  if (!resolved_link_.empty()) {
    run({"resolvectl", "revert", resolved_link_});
    state_->remove("resolved " + resolved_link_);
    resolved_link_.clear();
  }
  if (!resolv_backup_.empty()) {
    std::error_code ec;
    std::filesystem::copy_file(resolv_backup_, resolv_conf, std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove(resolv_backup_, ec);
    state_->remove("resolv " + resolv_backup_);
    resolv_backup_.clear();
  }
}

core::Status ClientProtect::protect_endpoint(core::Ipv4 server) {
  auto via = get_route(server);
  if (!via) {
    return fail(via.error());
  }
  state_->add(route_line(server, *via));
  if (auto s = add_route_via(core::Ipv4Prefix{server, 32}, *via); !s) {
    state_->remove(route_line(server, *via));
    return s;
  }
  routes_.emplace_back(server, *via);
  return {};
}

core::Status ClientProtect::reprotect(core::Ipv4 server) {
  release();
  auto via = get_default_route();
  if (!via) {
    return fail(via.error());
  }
  state_->add(route_line(server, *via));
  if (auto st = add_route_via(core::Ipv4Prefix{server, 32}, *via); !st) {
    state_->remove(route_line(server, *via));
    return st;
  }
  routes_.emplace_back(server, *via);
  return {};
}

ClientNetWatch::~ClientNetWatch() { stop(); }

core::Status ClientNetWatch::start(core::Loop& loop, std::function<void()> on_change) {
  stop();
  fd_ = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
  if (fd_ < 0) {
    return fail(Errc::socket);
  }
  sockaddr_nl sa{};
  sa.nl_family = AF_NETLINK;
  sa.nl_groups = RTMGRP_IPV4_ROUTE;
  if (::bind(fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
    ::close(fd_);
    fd_ = -1;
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
  std::array<std::uint8_t, 8192> buf{};
  bool changed = false;
  for (;;) {
    auto n = ::recv(fd_, buf.data(), buf.size(), 0);
    if (n <= 0) {
      break;
    }
    auto len = static_cast<std::size_t>(n);
    for (auto* h = reinterpret_cast<nlmsghdr*>(buf.data()); NLMSG_OK(h, len); h = NLMSG_NEXT(h, len)) {
      RouteInfo info;
      std::uint32_t prio = 0;
      if (parse_default_route(h, info, prio)) {
        changed = true;
      }
    }
  }
  if (changed && debounce_) {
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

void ClientProtect::release() {
  for (auto it = routes_.rbegin(); it != routes_.rend(); ++it) {
    (void)del_route_via(core::Ipv4Prefix{it->first, 32}, it->second);
    state_->remove(route_line(it->first, it->second));
  }
  routes_.clear();
}

}
