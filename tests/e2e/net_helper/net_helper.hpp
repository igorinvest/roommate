#pragma once

#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/sha.h>
#include <sys/socket.h>
#include <unistd.h>

// Shared by the parts of net_helper. Nothing here comes from Roommate's own code: the helper judges
// that code, and a mistake shared by both would not be seen.
namespace net_helper {

using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;

class Socket {
public:
  explicit Socket(int fd) : fd_(fd) {}
  Socket(Socket&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  Socket& operator=(Socket&&) = delete;
  ~Socket() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  int fd() const noexcept { return fd_; }

private:
  int fd_;
};

// Reads big-endian numbers in order; a read past the end throws, so cut-off input never passes a check.
class Reader {
public:
  explicit Reader(View data) : data_(data) {}
  std::uint8_t u8() { return take(1)[0]; }
  std::uint16_t u16() {
    const auto d = take(2);
    return static_cast<std::uint16_t>((d[0] << 8) | d[1]);
  }
  std::uint32_t u32() {
    const std::uint32_t high = u16();
    return (high << 16) | u16();
  }
  View take(std::size_t n) {
    if (n > data_.size() - at_) {
      throw std::runtime_error("cut-off data");
    }
    const auto out = data_.subspan(at_, n);
    at_ += n;
    return out;
  }
  std::size_t at() const noexcept { return at_; }
  bool done() const noexcept { return at_ == data_.size(); }

private:
  View data_;
  std::size_t at_ = 0;
};

inline void put16(Bytes& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v >> 8));
  out.push_back(static_cast<std::uint8_t>(v));
}

class Sha256 {
public:
  Sha256() { SHA256_Init(&ctx_); }
  void add(View data) { SHA256_Update(&ctx_, data.data(), data.size()); }
  std::string hex() {
    std::uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256_Final(digest, &ctx_);
    std::string out;
    for (const auto b : digest) {
      char two[3];
      std::snprintf(two, sizeof(two), "%02x", b);
      out += two;
    }
    return out;
  }

private:
  SHA256_CTX ctx_;
};

sockaddr_in address(const std::string& ip, std::uint16_t port);

// An address of either kind.
struct AnyAddress {
  sockaddr_storage data{};
  socklen_t size = sizeof(data);
  sockaddr* get() { return reinterpret_cast<sockaddr*>(&data); }
  const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&data); }
  int family() const { return data.ss_family; }
  std::string ip() const;
};
AnyAddress any_address(const std::string& ip, std::uint16_t port);

Socket udp_socket(int timeout_s = 0, int family = AF_INET);
// Connects within the time or throws std::system_error with the reason.
Socket tcp_connect(const std::string& ip, std::uint16_t port, int timeout_s);
Bytes read_file(const std::string& path);

// Servers: they run until they are killed.
int dns(const std::string& bind_ip, const std::vector<std::string>& answers);
int udp_echo(const std::string& bind_ip, std::uint16_t port);
int upload_sink(const std::string& bind_ip, std::uint16_t port, const std::string& out);
int http_files(const std::string& bind_ip, std::uint16_t port, const std::string& root);
int https_files(const std::string& bind_ip, std::uint16_t port, const std::string& root, const std::string& cert,
                const std::string& key);

// Clients.
int resolve(const std::string& name, std::string server, std::uint16_t type = 1);
int udp_probe(const std::string& ip, std::uint16_t port, std::uint32_t count, std::size_t size);
int connect_once(const std::string& ip, std::uint16_t port);
int hold(const std::string& ip, std::uint16_t port, const std::string& path, int count, int seconds);
int in_prefix(const std::string& ip, const std::string& prefix);
int h3_get(const std::string& ip, std::uint16_t port, const std::string& path, int timeout_s);

// Traffic recorded by tcpdump.
int flight_sizes(const std::string& pcap, std::uint16_t port);
int mid_records(const std::string& pcap, std::uint16_t port, std::size_t low, std::size_t high);
int same_ja4(const std::string& pcap, std::uint16_t port, const std::string& reference);
int replay_hello(const std::string& pcap, const std::string& ip, std::uint16_t port);

}
