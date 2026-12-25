#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/io/poll.hpp"
#include "server/sessions/session.hpp"

namespace roommate::server {

class ServerCore;

// Moves IP packets between the sessions and the server's tunnel interface.
class PacketPath {
public:
  explicit PacketPath(ServerCore& server) : server_(server) {}
  ~PacketPath() { close(); }
  PacketPath(const PacketPath&) = delete;
  PacketPath& operator=(const PacketPath&) = delete;

  core::Status open();
  void stop_reading() { poll_.reset(); }
  void close();

  void from_client(Session& s, std::span<const std::uint8_t> pkt);
  void to_client(core::Ipv4 client, std::span<const std::uint8_t> pkt);

private:
  void to_gateway(Session& s, std::span<const std::uint8_t> pkt);
  void to_internet(std::span<const std::uint8_t> pkt);
  void on_readable(int status);
  void from_internet(std::span<std::uint8_t> pkt);

  ServerCore& server_;
  int fd_ = -1;
  std::unique_ptr<core::Poll> poll_;
  std::array<std::uint8_t, 65536> read_buffer_{};
  // For a packet whose destination changes: the one the client sent is read-only.
  std::array<std::uint8_t, 65536> rewrite_buffer_{};
};

}
