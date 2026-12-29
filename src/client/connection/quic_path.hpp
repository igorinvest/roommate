#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/io/socket.hpp"
#include "core/io/udp.hpp"
#include "core/quic/quic.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/wire/capsule.hpp"
#include "core/wire/proto.hpp"

namespace roommate::client {

struct QuicLogin {
  core::Ipv4 server;
  std::string sni;
  std::string ca_file;
  std::vector<std::uint8_t> session_id;
  std::vector<std::uint8_t> secret;
};

class QuicPath {
public:
  struct Callbacks {
    std::function<void()> up;
    std::function<void()> closed;
    std::function<void(core::capsule::View)> capsule;
    std::function<void(std::span<const std::uint8_t>)> datagram;
    std::function<void(core::Errc)> failed;
    // conn() is about to go away: nothing may use it after this returns.
    std::function<void()> gone;
  };

  QuicPath(core::Loop& loop, core::ProtectSocket protect, Callbacks cb);
  ~QuicPath();
  QuicPath(const QuicPath&) = delete;
  QuicPath& operator=(const QuicPath&) = delete;

  bool start(const core::proto::UdpOffer& offer, const QuicLogin& login);
  void close();
  void drop();

  core::Pipe* pipe() const noexcept { return pipe_.get(); }
  core::quic::Conn* conn() const noexcept { return conn_.get(); }
  bool streams_offered() const noexcept { return streams_offered_; }

private:
  core::Loop& loop_;
  core::ProtectSocket protect_;
  Callbacks cb_;
  std::shared_ptr<core::quic::TlsContext> tls_;
  std::string pin_;  // what tls_ was made for
  std::unique_ptr<core::UdpSocket> udp_;
  std::unique_ptr<core::quic::Conn> conn_;
  std::unique_ptr<core::quic::QuicPipe> pipe_;
  bool streams_offered_ = false;
};

}
