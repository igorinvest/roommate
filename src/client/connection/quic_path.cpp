#include "client/connection/quic_path.hpp"

#include <netinet/in.h>

#include "core/wire/auth.hpp"
#include "core/base/base64.hpp"

namespace roommate::client {

QuicPath::QuicPath(core::Loop& loop, std::function<void(int)> protect, Callbacks cb, StreamCallbacks streams)
    : loop_(loop), protect_(std::move(protect)), cb_(std::move(cb)), streams_(std::move(streams)) {}

QuicPath::~QuicPath() { drop(); }

bool QuicPath::start(const core::proto::UdpOffer& o, const QuicLogin& login) {
  close();
  if (login.session_id.empty() || o.endpoints.empty() || o.alpn != core::quic::alpn) {
    return false;
  }
  auto token = core::base64::decode(o.quic_token);
  if (!token) {
    return false;
  }
  const auto& ep = o.endpoints.front();
  core::Ipv4 ip = login.server;
  if (!ep.host.empty()) {
    auto r = core::Ipv4::parse(ep.host);
    if (!r || *r != login.server) {
      return false;
    }
    ip = *r;
  }
  if (!tls_ || pin_ != o.pin) {
    auto t = core::quic::TlsContext::client(login.ca_file, o.pin);
    if (!t) {
      cb_.failed(t.error());
      return false;
    }
    tls_ = std::move(*t);
    pin_ = o.pin;
  }
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(ep.port);
  sa.sin_addr.s_addr = htonl(ip.value);
  const auto remote = core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
  auto sock = core::UdpSocket::connect(
      loop_, remote,
      [this](std::span<const std::uint8_t> pkt, const core::Address& from) {
        if (conn_) {
          conn_->on_packet(pkt, from);
        }
      },
      protect_);
  if (!sock) {
    cb_.failed(sock.error());
    return false;
  }
  udp_ = std::move(*sock);
  core::quic::ConnCallbacks cb;
  cb.send = [this](std::span<const std::uint8_t> d, const core::Address& to) {
    if (udp_) {
      udp_->send(d, to);
    }
  };
  cb.on_response = [this](int st) {
    if (st == 200 && conn_) {
      pipe_ = std::make_unique<core::quic::QuicPipe>(*conn_);
      cb_.up();
    }
  };
  cb.on_capsule = [this](core::capsule::View v) { cb_.capsule(v); };
  cb.on_datagram = [this](std::span<const std::uint8_t> d) { cb_.datagram(d); };
  cb.on_closed = [this](core::Errc) { cb_.closed(); };
  cb.on_connect_response = [this](std::int64_t id, int st) { streams_.on_response(id, st); };
  cb.on_stream_data = [this](std::int64_t id, std::span<const std::uint8_t> d) { streams_.on_data(id, d); };
  cb.on_stream_fin = [this](std::int64_t id) { streams_.on_fin(id); };
  cb.on_stream_closed = [this](std::int64_t id) { streams_.on_closed(id); };
  cb.on_stream_writable = [this](std::int64_t id) { streams_.on_writable(id); };
  streams_offered_ = o.streams;
  core::quic::Conn::ClientConfig cfg;
  cfg.sni = login.sni;
  cfg.token = std::move(*token);
  cfg.local = udp_->local();
  cfg.remote = remote;
  cfg.idle_timeout = std::chrono::seconds{8};
  auto c = core::quic::Conn::client(loop_, tls_, cfg, std::move(cb));
  if (!c) {
    udp_.reset();
    return false;
  }
  conn_ = std::move(*c);
  std::vector<std::uint8_t> hdr = login.session_id;
  const auto proof = core::auth::quic_session_proof(login.secret, login.session_id);
  hdr.insert(hdr.end(), proof.begin(), proof.end());
  core::quic::QuicRequest r;
  r.protocol = std::string(core::quic::connect_ip_protocol);
  r.authority = cfg.sni;
  r.path = std::string(core::quic::connect_ip_path);
  r.session = core::base64::encode(hdr, true);
  if (!conn_->submit_connect_ip(std::move(r))) {
    close();
    return false;
  }
  return true;
}

void QuicPath::close() {
  streams_.on_gone();
  pipe_.reset();
  if (conn_) {
    conn_->close();
  }
  conn_.reset();
  udp_.reset();
}

void QuicPath::drop() {
  streams_.on_gone();
  pipe_.reset();
  conn_.reset();
  udp_.reset();
}

}
