#include "net_helper.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

#include <fcntl.h>
#include <poll.h>

namespace net_helper {

sockaddr_in address(const std::string& ip, std::uint16_t port) {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(port);
  if (inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) != 1) {
    throw std::invalid_argument("not an IPv4 address: " + ip);
  }
  return sa;
}

AnyAddress any_address(const std::string& ip, std::uint16_t port) {
  AnyAddress out;
  if (ip.find(':') == std::string::npos) {
    const auto v4 = address(ip, port);
    std::memcpy(&out.data, &v4, sizeof(v4));
    out.size = sizeof(v4);
    return out;
  }
  sockaddr_in6 v6{};
  v6.sin6_family = AF_INET6;
  v6.sin6_port = htons(port);
  if (inet_pton(AF_INET6, ip.c_str(), &v6.sin6_addr) != 1) {
    throw std::invalid_argument("not an address: " + ip);
  }
  std::memcpy(&out.data, &v6, sizeof(v6));
  out.size = sizeof(v6);
  return out;
}

std::string AnyAddress::ip() const {
  char text[INET6_ADDRSTRLEN] = {};
  if (family() == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(&data)->sin6_addr, text, sizeof(text));
  } else {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(&data)->sin_addr, text, sizeof(text));
  }
  return text;
}

Socket udp_socket(int timeout_s, int family) {
  Socket s(socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0));
  if (s.fd() < 0) {
    throw std::system_error(errno, std::generic_category(), "socket");
  }
  const timeval tv{timeout_s, 0};
  setsockopt(s.fd(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  return s;
}

Socket tcp_connect(const std::string& ip, std::uint16_t port, int timeout_s) {
  const auto sa = any_address(ip, port);
  Socket s(socket(sa.family(), SOCK_STREAM | SOCK_CLOEXEC, 0));
  const int flags = fcntl(s.fd(), F_GETFL);
  fcntl(s.fd(), F_SETFL, flags | O_NONBLOCK);
  int error = 0;
  if (connect(s.fd(), sa.get(), sa.size) != 0) {
    error = errno;
    if (error == EINPROGRESS) {
      pollfd p{s.fd(), POLLOUT, 0};
      if (poll(&p, 1, timeout_s * 1000) == 1) {
        socklen_t len = sizeof(error);
        getsockopt(s.fd(), SOL_SOCKET, SO_ERROR, &error, &len);
      } else {
        error = ETIMEDOUT;
      }
    }
  }
  if (error != 0) {
    throw std::system_error(error, std::generic_category(), "connect");
  }
  fcntl(s.fd(), F_SETFL, flags);
  const timeval tv{timeout_s, 0};
  setsockopt(s.fd(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  return s;
}

Bytes read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream all;
  if (!f || !(all << f.rdbuf())) {
    throw std::runtime_error("cannot read " + path);
  }
  const auto text = std::move(all).str();
  return {text.begin(), text.end()};
}

int resolve(const std::string& name, std::string server, std::uint16_t asked) {
  if (server.empty()) {
    std::ifstream conf("/etc/resolv.conf");
    for (std::string line; server.empty() && std::getline(conf, line);) {
      std::istringstream words(line);
      std::string key, value;
      if (words >> key >> value && key == "nameserver") {
        server = value;
      }
    }
  }
  constexpr std::uint16_t id = 0x4242;
  Bytes query;
  for (const auto v : {static_cast<int>(id), 0x0100, 1, 0, 0, 0}) {
    put16(query, static_cast<std::uint32_t>(v));
  }
  std::istringstream labels(name);
  for (std::string label; std::getline(labels, label, '.');) {
    query.push_back(static_cast<std::uint8_t>(label.size()));
    query.insert(query.end(), label.begin(), label.end());
  }
  query.push_back(0);
  put16(query, asked);
  put16(query, 1);

  const auto s = udp_socket(3);
  const auto to = address(server, 53);
  sendto(s.fd(), query.data(), query.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
  std::uint8_t buf[4096];
  const auto n = recv(s.fd(), buf, sizeof(buf), 0);
  if (n < 0) {
    std::printf("no answer\n");
    return 1;
  }

  Reader r({buf, static_cast<std::size_t>(n)});
  const auto skip_name = [&r] {
    while (const auto len = r.u8()) {
      if ((len & 0xc0) == 0xc0) {
        r.u8();
        return;
      }
      r.take(len);
    }
  };
  if (r.u16() != id) {
    std::printf("answer to another question\n");
    return 1;
  }
  const auto flags = r.u16();
  r.u16();
  const auto count = r.u16();
  r.take(4);
  skip_name();
  r.take(4);
  std::string found;
  for (int i = 0; i < count; ++i) {
    skip_name();
    const auto type = r.u16();
    r.take(6);
    const auto data = r.take(r.u16());
    if (type == 1 && data.size() == 4) {
      char ip[INET_ADDRSTRLEN] = {};
      inet_ntop(AF_INET, data.data(), ip, sizeof(ip));
      found += (found.empty() ? "" : " ") + std::string(ip);
    } else if (type == 28 && data.size() == 16) {
      char ip[INET6_ADDRSTRLEN] = {};
      inet_ntop(AF_INET6, data.data(), ip, sizeof(ip));
      found += (found.empty() ? "" : " ") + std::string(ip);
    }
  }
  if (found.empty()) {
    std::printf("rcode=%d\n", flags & 0xf);
    return 1;
  }
  std::printf("%s\n", found.c_str());
  return 0;
}

int udp_probe(const std::string& ip, std::uint16_t port, std::uint32_t count, std::size_t size) {
  // In bursts: replies wait in this socket's buffer, which holds about 160 of 512 bytes. A longer
  // burst could overflow it before the first read, and look like loss in the tunnel.
  constexpr std::uint32_t burst = 50;
  if (size < 4) {
    throw std::invalid_argument("size must be at least 4");
  }
  const auto to = any_address(ip, port);
  const auto s = udp_socket(2, to.family());
  std::set<std::uint32_t> got;
  for (std::uint32_t first = 0; first < count; first += burst) {
    const auto end = std::min(first + burst, count);
    std::set<std::uint32_t> missing;
    for (auto i = first; i < end; ++i) {
      Bytes d(size, 'x');
      const auto wire = htonl(i);
      std::copy_n(reinterpret_cast<const std::uint8_t*>(&wire), 4, d.begin());
      sendto(s.fd(), d.data(), d.size(), 0, to.get(), to.size);
      missing.insert(i);
    }
    Bytes buf(65535);
    while (!missing.empty()) {
      const auto n = recv(s.fd(), buf.data(), buf.size(), 0);
      if (n < 0) {
        break;
      }
      if (static_cast<std::size_t>(n) == size) {
        const auto i = Reader(buf).u32();
        if (i < count) {
          got.insert(i);
        }
        missing.erase(i);
      }
    }
  }
  std::printf("%zu/%u\n", got.size(), count);
  return got.size() * 100 >= std::size_t{count} * 98 ? 0 : 1;
}

int connect_once(const std::string& ip, std::uint16_t port) {
  try {
    tcp_connect(ip, port, 6);
  } catch (const std::system_error& e) {
    std::printf("%s\n", e.code() == std::errc::connection_refused ? "refused" : e.what());
    return 1;
  }
  std::printf("connected\n");
  return 0;
}

int hold(const std::string& ip, std::uint16_t port, const std::string& path, int count, int seconds) {
  const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + ip + "\r\n\r\n";
  std::vector<Socket> all;
  for (int i = 0; i < count; ++i) {
    all.push_back(tcp_connect(ip, port, 10));
    if (send(all.back().fd(), request.data(), request.size(), 0) < 0) {
      throw std::system_error(errno, std::generic_category(), "send");
    }
  }
  std::printf("holding\n");
  sleep(static_cast<unsigned>(seconds));
  return 0;
}

int in_prefix(const std::string& ip, const std::string& prefix) {
  const auto slash = prefix.find('/');
  unsigned bits = 33;
  if (slash != std::string::npos) {
    std::from_chars(prefix.data() + slash + 1, prefix.data() + prefix.size(), bits);
  }
  if (bits > 32) {
    throw std::invalid_argument("not a prefix: " + prefix);
  }
  const auto a = ntohl(address(ip, 0).sin_addr.s_addr);
  const auto b = ntohl(address(prefix.substr(0, slash), 0).sin_addr.s_addr);
  const auto mask = static_cast<std::uint32_t>(~std::uint64_t{0} << (32 - bits));
  return (a & mask) == (b & mask) ? 0 : 1;
}

}
