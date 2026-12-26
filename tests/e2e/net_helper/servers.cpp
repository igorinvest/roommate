#include "net_helper.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>

#include <openssl/ssl.h>

namespace net_helper {

namespace {

[[noreturn]] void fail(const char* what) { throw std::system_error(errno, std::generic_category(), what); }

void bind_to(const Socket& s, const std::string& ip, std::uint16_t port) {
  const auto sa = any_address(ip, port);
  if (bind(s.fd(), sa.get(), sa.size) != 0) {
    fail("bind");
  }
}

Socket listen_on(const std::string& ip, std::uint16_t port) {
  Socket s(socket(any_address(ip, port).family(), SOCK_STREAM | SOCK_CLOEXEC, 0));
  const int on = 1;
  setsockopt(s.fd(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  bind_to(s, ip, port);
  if (listen(s.fd(), 64) != 0) {
    fail("listen");
  }
  return s;
}

struct Peer {
  Socket socket;
  std::string ip;
};

Peer accept_from(const Socket& listener) {
  for (;;) {
    AnyAddress sa;
    const int fd = accept4(listener.fd(), sa.get(), &sa.size, SOCK_CLOEXEC);
    if (fd >= 0) {
      return {Socket(fd), sa.ip()};
    }
    if (errno != EINTR && errno != ECONNABORTED) {
      fail("accept");
    }
  }
}

bool read_exactly(int fd, std::span<std::uint8_t> out) {
  while (!out.empty()) {
    const auto n = recv(fd, out.data(), out.size(), 0);
    if (n <= 0) {
      return false;
    }
    out = out.subspan(static_cast<std::size_t>(n));
  }
  return true;
}

// By name and type.
using Answers = std::map<std::pair<std::string, std::uint16_t>, Bytes>;

std::optional<Bytes> dns_answer(View query, const Answers& answers) {
  try {
    Reader r(query);
    const auto id = r.u16();
    r.take(10);
    std::string name;
    while (const auto len = r.u8()) {
      for (const auto c : r.take(len)) {
        name += static_cast<char>(std::tolower(c));
      }
      name += '.';
    }
    if (!name.empty()) {
      name.pop_back();
    }
    const auto type = r.u16();
    r.u16();
    std::printf("%s\n", name.c_str());
    const auto found = answers.find({name, type});
    const bool give = found != answers.end();
    const bool known = give || answers.contains({name, 1}) || answers.contains({name, 28});
    Bytes out;
    put16(out, id);
    put16(out, known ? 0x8180 : 0x8183);
    put16(out, 1);
    put16(out, give ? 1 : 0);
    put16(out, 0);
    put16(out, 0);
    const auto question = query.subspan(12, r.at() - 12);
    out.insert(out.end(), question.begin(), question.end());
    if (give) {
      // The name is the question's; class IN, 30 seconds.
      put16(out, 0xc00c);
      put16(out, type);
      const std::uint8_t record[] = {0, 1, 0, 0, 0, 30};
      out.insert(out.end(), std::begin(record), std::end(record));
      put16(out, static_cast<std::uint32_t>(found->second.size()));
      out.insert(out.end(), found->second.begin(), found->second.end());
    }
    return out;
  } catch (const std::runtime_error&) {
    return std::nullopt;
  }
}

void dns_over_tcp(const Socket& listener, const Answers& answers) {
  for (;;) {
    const auto peer = accept_from(listener);
    std::uint8_t len[2];
    if (!read_exactly(peer.socket.fd(), len)) {
      continue;
    }
    Bytes query(static_cast<std::size_t>((len[0] << 8) | len[1]));
    if (!read_exactly(peer.socket.fd(), query)) {
      continue;
    }
    if (const auto a = dns_answer(query, answers)) {
      Bytes out;
      put16(out, static_cast<std::uint32_t>(a->size()));
      out.insert(out.end(), a->begin(), a->end());
      send(peer.socket.fd(), out.data(), out.size(), 0);
    }
  }
}

// One HTTP connection, plain or TLS. A failed read or write ends it.
struct Stream {
  std::function<int(std::uint8_t*, int)> read;
  std::function<bool(View)> write;
};

std::string listing(const std::filesystem::path& dir) {
  std::string out;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    out += e.path().filename().string() + "\n";
  }
  return out;
}

// One request per connection, as HTTP/1.0: the end of the file is the end of the connection.
void serve(const Stream& stream, const std::string& ip, const std::filesystem::path& root) {
  std::string head;
  while (head.find("\r\n\r\n") == std::string::npos) {
    std::uint8_t buf[4096];
    const int n = stream.read(buf, sizeof(buf));
    if (n <= 0 || head.size() > 65536) {
      return;
    }
    head.append(reinterpret_cast<const char*>(buf), static_cast<std::size_t>(n));
  }
  const auto line = head.substr(0, head.find("\r\n"));
  const auto method = line.substr(0, line.find(' '));
  const auto from = std::min(line.size(), method.size() + 1);
  const auto path = line.substr(from, line.find_first_of(" ?", from) - from);

  std::error_code ec;
  int status = 200;
  std::string text;
  std::ifstream file;
  std::uintmax_t size = 0;
  auto target = root / path.substr(std::min(path.find_first_not_of('/'), path.size()));
  if (std::filesystem::is_directory(target, ec) && std::filesystem::exists(target / "index.html", ec)) {
    target /= "index.html";
  }
  if (method != "GET" && method != "HEAD") {
    status = 501;
  } else if (path.empty() || path[0] != '/' || path.find("..") != std::string::npos) {
    status = 400;
  } else if (std::filesystem::is_directory(target, ec)) {
    text = listing(target);
    size = text.size();
  } else {
    file.open(target, std::ios::binary);
    size = file ? std::filesystem::file_size(target, ec) : 0;
    status = file && !ec ? 200 : 404;
  }
  std::printf("%s - \"%s\" %d\n", ip.c_str(), line.c_str(), status);

  const auto reply = "HTTP/1.0 " + std::to_string(status) + (status == 200 ? " OK" : " Error") +
                     "\r\nContent-Length: " + std::to_string(status == 200 ? size : 0) +
                     "\r\nConnection: close\r\n\r\n" + (method == "HEAD" ? "" : text);
  if (!stream.write({reinterpret_cast<const std::uint8_t*>(reply.data()), reply.size()}) || status != 200 ||
      method == "HEAD") {
    return;
  }
  Bytes chunk(65536);
  while (file.is_open()) {
    file.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    const auto n = static_cast<std::size_t>(file.gcount());
    if (n == 0 || !stream.write({chunk.data(), n})) {
      return;
    }
  }
}

bool send_all(int fd, View data) {
  while (!data.empty()) {
    const auto n = send(fd, data.data(), data.size(), 0);
    if (n <= 0) {
      return false;
    }
    data = data.subspan(static_cast<std::size_t>(n));
  }
  return true;
}

// Closing with unread input would reset the connection and could cut off the reply.
void finish_writing(int fd) {
  shutdown(fd, SHUT_WR);
  std::uint8_t rest[1024];
  while (recv(fd, rest, sizeof(rest), 0) > 0) {
  }
}

// Every connection has its own thread. The servers never return, so the threads may use their data.
template <typename Handler>
[[noreturn]] void each_connection(const Socket& listener, const Handler& handler) {
  for (;;) {
    std::thread([&handler, peer = accept_from(listener)] {
      try {
        handler(peer);
      } catch (const std::exception& e) {
        std::printf("%s - %s\n", peer.ip.c_str(), e.what());
      }
    }).detach();
  }
}

}

int dns(const std::string& bind_ip, const std::vector<std::string>& answers) {
  Answers known;
  for (const auto& a : answers) {
    const auto eq = a.find('=');
    if (eq == std::string::npos) {
      throw std::invalid_argument("not NAME=ADDRESS: " + a);
    }
    const auto ip = any_address(a.substr(eq + 1), 0);
    const bool v6 = ip.family() == AF_INET6;
    const auto* raw = v6 ? reinterpret_cast<const std::uint8_t*>(&reinterpret_cast<const sockaddr_in6*>(&ip.data)->sin6_addr)
                         : reinterpret_cast<const std::uint8_t*>(&reinterpret_cast<const sockaddr_in*>(&ip.data)->sin_addr);
    known[{a.substr(0, eq), v6 ? 28 : 1}] = Bytes(raw, raw + (v6 ? 16 : 4));
  }
  const auto udp = udp_socket();
  bind_to(udp, bind_ip, 53);
  const auto tcp = listen_on(bind_ip, 53);
  std::thread([&] { dns_over_tcp(tcp, known); }).detach();
  for (;;) {
    std::uint8_t buf[4096];
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    const auto n = recvfrom(udp.fd(), buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &len);
    if (n < 0) {
      continue;
    }
    if (const auto a = dns_answer({buf, static_cast<std::size_t>(n)}, known)) {
      sendto(udp.fd(), a->data(), a->size(), 0, reinterpret_cast<const sockaddr*>(&from), len);
    }
  }
}

int udp_echo(const std::string& bind_ip, std::uint16_t port) {
  const auto s = udp_socket(0, any_address(bind_ip, port).family());
  bind_to(s, bind_ip, port);
  Bytes buf(65535);
  for (;;) {
    AnyAddress from;
    const auto n = recvfrom(s.fd(), buf.data(), buf.size(), 0, from.get(), &from.size);
    if (n >= 0) {
      sendto(s.fd(), buf.data(), static_cast<std::size_t>(n), 0, from.get(), from.size);
    }
  }
}

int upload_sink(const std::string& bind_ip, std::uint16_t port, const std::string& out) {
  const auto listener = listen_on(bind_ip, port);
  Bytes buf(65536);
  for (;;) {
    const auto peer = accept_from(listener);
    Sha256 sha;
    ssize_t n = 0;
    while ((n = recv(peer.socket.fd(), buf.data(), buf.size(), 0)) > 0) {
      sha.add({buf.data(), static_cast<std::size_t>(n)});
    }
    if (n < 0) {
      std::printf("upload broken off\n");
      continue;
    }
    std::ofstream(out) << sha.hex() << "\n";
  }
}

int http_files(const std::string& bind_ip, std::uint16_t port, const std::string& root) {
  const auto listener = listen_on(bind_ip, port);
  each_connection(listener, [&root](const Peer& peer) {
    const int fd = peer.socket.fd();
    serve({[fd](std::uint8_t* d, int n) { return static_cast<int>(recv(fd, d, static_cast<std::size_t>(n), 0)); },
           [fd](View d) { return send_all(fd, d); }},
          peer.ip, root);
    finish_writing(fd);
  });
}

int https_files(const std::string& bind_ip, std::uint16_t port, const std::string& root, const std::string& cert,
                const std::string& key) {
  const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
  if (!ctx || SSL_CTX_use_certificate_chain_file(ctx.get(), cert.c_str()) != 1 ||
      SSL_CTX_use_PrivateKey_file(ctx.get(), key.c_str(), SSL_FILETYPE_PEM) != 1) {
    throw std::runtime_error("cannot use the certificate " + cert);
  }
  const auto listener = listen_on(bind_ip, port);
  each_connection(listener, [&](const Peer& peer) {
    const std::unique_ptr<SSL, decltype(&SSL_free)> ssl(SSL_new(ctx.get()), SSL_free);
    SSL_set_fd(ssl.get(), peer.socket.fd());
    if (SSL_accept(ssl.get()) != 1) {
      std::printf("%s - TLS handshake failed\n", peer.ip.c_str());
      return;
    }
    auto* s = ssl.get();
    serve({[s](std::uint8_t* d, int n) { return SSL_read(s, d, n); },
           [s](View d) { return SSL_write(s, d.data(), static_cast<int>(d.size())) > 0; }},
          peer.ip, root);
    SSL_shutdown(s);
    finish_writing(peer.socket.fd());
  });
}

}
