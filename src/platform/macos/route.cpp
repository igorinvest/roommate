#include <array>
#include <atomic>
#include <charconv>
#include <cstring>
#include <vector>

#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "platform/macos/route.hpp"

namespace roommate::platform::mac {

using core::Errc;
using core::fail;

namespace {

std::atomic<int> next_seq{1};

std::size_t roundup(std::size_t n) {
  return n > 0 ? 1 + ((n - 1) | (sizeof(std::uint32_t) - 1)) : sizeof(std::uint32_t);
}

sockaddr_in in4(std::uint32_t v) {
  sockaddr_in sa{};
  sa.sin_len = sizeof(sa);
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(v);
  return sa;
}

sockaddr_in6 in6(core::Ipv6 addr) {
  const auto a = addr.bytes();
  sockaddr_in6 sa{};
  sa.sin6_len = sizeof(sa);
  sa.sin6_family = AF_INET6;
  std::memcpy(&sa.sin6_addr, a.data(), 16);
  return sa;
}

sockaddr_dl link(unsigned ifindex) {
  sockaddr_dl sa{};
  sa.sdl_len = sizeof(sa);
  sa.sdl_family = AF_LINK;
  sa.sdl_index = static_cast<std::uint16_t>(ifindex);
  return sa;
}

class Message {
public:
  Message(int type, int flags) {
    hdr_.rtm_version = RTM_VERSION;
    hdr_.rtm_type = static_cast<std::uint8_t>(type);
    hdr_.rtm_flags = flags;
    hdr_.rtm_seq = next_seq.fetch_add(1);
    hdr_.rtm_pid = ::getpid();
  }

  template <typename Sa>
  void add(int bit, const Sa& sa) {
    hdr_.rtm_addrs |= bit;
    const auto* p = reinterpret_cast<const std::uint8_t*>(&sa);
    body_.insert(body_.end(), p, p + sizeof(Sa));
    body_.resize(body_.size() - sizeof(Sa) + roundup(sizeof(Sa)), 0);
  }

  std::vector<std::uint8_t> bytes() {
    hdr_.rtm_msglen = static_cast<std::uint16_t>(sizeof(hdr_) + body_.size());
    std::vector<std::uint8_t> out(sizeof(hdr_));
    std::memcpy(out.data(), &hdr_, sizeof(hdr_));
    out.insert(out.end(), body_.begin(), body_.end());
    return out;
  }

  int seq() const noexcept { return hdr_.rtm_seq; }

private:
  rt_msghdr hdr_{};
  std::vector<std::uint8_t> body_;
};

core::Status send_only(Message& m) {
  const int s = ::socket(PF_ROUTE, SOCK_RAW, AF_UNSPEC);
  if (s < 0) {
    return fail(Errc::socket);
  }
  auto b = m.bytes();
  const auto n = ::write(s, b.data(), b.size());
  const int err = errno;
  ::close(s);
  if (n == static_cast<long>(b.size()) || err == EEXIST) {
    return {};
  }
  return fail(Errc::io);
}

void add_gateway(Message& m, const Gateway& gw) {
  if (gw.addr) {
    m.add(RTA_GATEWAY, in4(gw.addr->value));
  } else {
    m.add(RTA_GATEWAY, link(gw.ifindex));
  }
}

core::Status change(int type, core::Prefix p, const Gateway& gw) {
  int flags = RTF_UP | RTF_STATIC;
  if (gw.addr) {
    flags |= RTF_GATEWAY;
  }
  const bool host = p == core::Prefix(p.addr);
  if (host) {
    flags |= RTF_HOST;
  }
  Message m(type, flags);
  if (p.is_v4()) {
    m.add(RTA_DST, in4(p.v4().network().value));
  } else {
    m.add(RTA_DST, in6(p.v6().network()));
  }
  add_gateway(m, gw);
  if (!host && p.is_v4()) {
    m.add(RTA_NETMASK, in4(p.v4().mask()));
  } else if (!host) {
    m.add(RTA_NETMASK, in6(core::Ipv6{p.v6().mask()}));
  }
  return send_only(m);
}

}

core::Result<Gateway> route_get(core::Ipv4 dst, bool exact_default) {
  const int s = ::socket(PF_ROUTE, SOCK_RAW, AF_UNSPEC);
  if (s < 0) {
    return fail(Errc::socket);
  }
  Message m(RTM_GET, RTF_UP | (exact_default ? 0 : RTF_HOST));
  m.add(RTA_DST, in4(exact_default ? 0 : dst.value));
  if (exact_default) {
    m.add(RTA_NETMASK, in4(0));
  }
  auto b = m.bytes();
  if (::write(s, b.data(), b.size()) != static_cast<long>(b.size())) {
    ::close(s);
    return fail(Errc::io);
  }
  std::array<std::uint8_t, 2048> buf{};
  for (int tries = 0; tries < 64; ++tries) {
    const auto n = ::read(s, buf.data(), buf.size());
    if (n < static_cast<long>(sizeof(rt_msghdr))) {
      break;
    }
    const auto* h = reinterpret_cast<const rt_msghdr*>(buf.data());
    if (h->rtm_type != RTM_GET || h->rtm_seq != m.seq() || h->rtm_pid != ::getpid()) {
      continue;
    }
    ::close(s);
    if (h->rtm_errno != 0) {
      return fail(Errc::io);
    }
    Gateway gw;
    gw.ifindex = h->rtm_index;
    std::size_t off = sizeof(rt_msghdr);
    for (int bit = 0; bit < RTAX_MAX; ++bit) {
      if ((h->rtm_addrs & (1 << bit)) == 0) {
        continue;
      }
      if (off >= static_cast<std::size_t>(n)) {
        break;
      }
      const auto* sa = reinterpret_cast<const sockaddr*>(buf.data() + off);
      if (bit == RTAX_GATEWAY && (h->rtm_flags & RTF_GATEWAY) != 0 && sa->sa_family == AF_INET) {
        gw.addr = core::Ipv4{ntohl(reinterpret_cast<const sockaddr_in*>(sa)->sin_addr.s_addr)};
      }
      off += roundup(sa->sa_len);
    }
    if (!gw.addr && gw.ifindex == 0) {
      return fail(Errc::io);
    }
    return gw;
  }
  ::close(s);
  return fail(Errc::io);
}

core::Status route_add(core::Prefix p, const Gateway& gw) { return change(RTM_ADD, p, gw); }

core::Status route_del(core::Prefix p, const Gateway& gw) { return change(RTM_DELETE, p, gw); }

core::Status route_reject6(core::Ipv6Prefix p, bool add) {
  Message m(add ? RTM_ADD : RTM_DELETE, RTF_UP | RTF_STATIC | RTF_REJECT | RTF_GATEWAY);
  m.add(RTA_DST, in6(p.addr));
  m.add(RTA_GATEWAY, in6(core::Ipv6{1}));
  m.add(RTA_NETMASK, in6(core::Ipv6{p.mask()}));
  auto st = send_only(m);
  if (add) {
    return st;
  }
  return {};
}

std::string gateway_line(const Gateway& gw) {
  return (gw.addr ? gw.addr->str() : std::string("-")) + ' ' + std::to_string(gw.ifindex);
}

std::optional<Gateway> parse_gateway(const std::string& addr, const std::string& ifindex) {
  Gateway gw;
  if (addr != "-") {
    gw.addr = core::Ipv4::parse(addr);
    if (!gw.addr) {
      return std::nullopt;
    }
  }
  const auto* end = ifindex.data() + ifindex.size();
  auto [ptr, ec] = std::from_chars(ifindex.data(), end, gw.ifindex);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return gw;
}

}
