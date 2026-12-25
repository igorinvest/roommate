#include <cstdio>
#include <cstdlib>
#include <string>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "core/base/crypto.hpp"
#include "core/io/loop.hpp"
#include "core/quic/quic.hpp"
#include "server/fronts/quic_token.hpp"
#include "core/io/udp.hpp"

using namespace roommate::core;
namespace quic_token = roommate::server::quic_token;

int main(int argc, char** argv) {
  if (argc != 4) {
    return 2;
  }
  const std::string mode = argv[3];
  auto loop = Loop::create();
  if (!loop) {
    return 2;
  }
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(static_cast<std::uint16_t>(std::atoi(argv[2])));
  if (inet_pton(AF_INET, argv[1], &sa.sin_addr) != 1) {
    return 2;
  }
  const auto remote = Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
  std::size_t received = 0;
  auto sock = UdpSocket::connect(**loop, remote, [&](auto, const auto&) { ++received; });
  if (!sock) {
    return 2;
  }
  std::vector<std::uint8_t> token;
  if (mode == "forged") {
    quic_token::Key key = crypto::random_array<quic_token::key_size>();
    auth::SessionId sid = crypto::random_array<auth::session_id_size>();
    token = quic_token::mint(key, 0, sid, 4102444800);
  } else if (mode != "none") {
    return 2;
  }
  auto tls = quic::TlsContext::client("");
  if (!tls) {
    return 2;
  }
  quic::ConnCallbacks cb;
  auto* s = sock->get();
  cb.send = [s](auto d, const auto& to) { s->send(d, to); };
  quic::Conn::ClientConfig cfg;
  cfg.sni = "probe.invalid";
  cfg.token = token;
  cfg.local = s->local();
  cfg.remote = remote;
  auto conn = quic::Conn::client(**loop, *tls, cfg, std::move(cb));
  if (!conn) {
    return 2;
  }
  Timer done(**loop);
  done.start(std::chrono::milliseconds(3000), [&] { (*loop)->stop(); });
  (*loop)->run();
  std::printf("sent=%llu received=%zu\n", static_cast<unsigned long long>((*conn)->stats().packets_sent), received);
  conn->reset();
  sock->reset();
  return received == 0 ? 0 : 1;
}
