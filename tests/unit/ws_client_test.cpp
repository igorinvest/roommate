#include <gtest/gtest.h>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>
#include <utility>

#include "client/connection/ws_client.hpp"

namespace {

using roommate::client::close_text;
using roommate::client::WsClose;

// What the client reports when a web server answers its request for a WebSocket with `answer`.
std::pair<WsClose, int> closed_after(const std::string& answer) {
  const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof sa;
  EXPECT_EQ(::bind(listener, reinterpret_cast<const sockaddr*>(&sa), sizeof sa), 0);
  EXPECT_EQ(::listen(listener, 1), 0);
  EXPECT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&sa), &len), 0);
  std::thread web_server([&] {
    const int c = ::accept(listener, nullptr, nullptr);
    std::string request;
    char buf[2048];
    while (request.find("\r\n\r\n") == std::string::npos) {
      const auto n = ::read(c, buf, sizeof buf);
      if (n <= 0) {
        break;
      }
      request.append(buf, static_cast<std::size_t>(n));
    }
    EXPECT_EQ(::write(c, answer.data(), answer.size()), static_cast<ssize_t>(answer.size()));
    // Until the client has closed.
    while (::read(c, buf, sizeof buf) > 0) {
    }
    ::close(c);
  });

  auto loop = roommate::core::Loop::create();
  EXPECT_TRUE(loop);
  roommate::client::WsTarget target;
  target.host = "127.0.0.1";
  target.port = ntohs(sa.sin_port);
  target.tls = false;
  std::pair<WsClose, int> out{WsClose::none, 0};
  roommate::client::WsClient::Callbacks cb;
  cb.on_close = [&](WsClose why, int detail) {
    out = {why, detail};
    (*loop)->stop();
  };
  {
    roommate::client::WsClient ws(**loop, target, std::move(cb));
    EXPECT_TRUE(ws.connect(roommate::core::Ipv4{INADDR_LOOPBACK}));
    (*loop)->run();
  }
  web_server.join();
  ::close(listener);
  return out;
}

}

TEST(WsClient, ReportsWhatTheWebServerAnswered) {
  EXPECT_EQ(closed_after("HTTP/1.1 302 Found\r\nLocation: https://a.test/\r\n\r\n"), std::pair(WsClose::upgrade_failed, 302));
  EXPECT_EQ(closed_after("HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n"), std::pair(WsClose::upgrade_failed, 502));
  // Not HTTP, or a WebSocket that is not an answer to this request: no status to report.
  const auto noise = closed_after("hello\r\n\r\n");
  EXPECT_EQ(noise.first, WsClose::upgrade_failed);
  EXPECT_LT(noise.second, 100);
  const auto other = closed_after("HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: x\r\n\r\n");
  EXPECT_EQ(other.first, WsClose::upgrade_failed);
  EXPECT_LT(other.second, 100);
}

TEST(CloseText, SaysWhoAnsweredAndNothingForOurOwnClose) {
  EXPECT_NE(close_text(WsClose::upgrade_failed, 302).find("website answered instead of Roommate (302)"), std::string::npos);
  EXPECT_NE(close_text(WsClose::upgrade_failed, 502).find("does not answer (502)"), std::string::npos);
  EXPECT_NE(close_text(WsClose::upgrade_failed, 404).find("import link"), std::string::npos);
  EXPECT_EQ(close_text(WsClose::upgrade_failed, 2).find('('), std::string::npos);
  EXPECT_NE(close_text(WsClose::refused, 403).find("(403)"), std::string::npos);
  EXPECT_EQ(close_text(WsClose::local, 1000), "");
}
