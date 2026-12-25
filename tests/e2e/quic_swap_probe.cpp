// e2e helper: logs in as two users and tries to use one user's QUIC token for the other's session.
//
//   quic_swap_probe SERVER SNI CA_FILE TOKEN_A SECRET_A TOKEN_B SECRET_B
//
// Prints "own refused|up", "other_session ..." and "other_secret ...": the QUIC tunnel of a login with its own
// token, with another login's session, and with another user's secret. Exit 0 if only the first came up.

#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "client/connection/quic_path.hpp"
#include "client/connection/ws_client.hpp"
#include "core/base/base64.hpp"
#include "core/io/loop.hpp"
#include "core/wire/auth.hpp"
#include "core/wire/proto.hpp"

using namespace roommate;
namespace proto = core::proto;

namespace {

struct User {
  std::string token;
  std::vector<std::uint8_t> secret;
};

// One login over WebSocket, up to the server's offer of QUIC.
struct Login {
  Login(core::Loop& loop, const client::WsTarget& target, core::Ipv4 server, User user, std::function<void()> ready)
      : user_(std::move(user)), ready_(std::move(ready)) {
    client::WsClient::Callbacks cb;
    cb.on_open = [this] { ws_->send_text(proto::encode(proto::Connect{user_.token, std::nullopt})); };
    cb.on_text = [this](std::string_view text) { on_text(text); };
    cb.on_close = [](client::WsClose, int) {};
    ws_ = std::make_unique<client::WsClient>(loop, target, std::move(cb));
    ws_->connect(server);
  }

  void on_text(std::string_view text) {
    auto m = proto::decode(text);
    if (!m) {
      return;
    }
    if (auto* c = std::get_if<proto::Challenge>(&*m)) {
      if (auto nonce = core::base64::decode(c->nonce)) {
        const auto proof = core::auth::login_proof(user_.secret, *nonce, user_.token);
        ws_->send_text(proto::encode(proto::Auth{core::base64::encode(proof, true)}));
      }
    } else if (auto* s = std::get_if<proto::SessionInfo>(&*m)) {
      session = core::base64::decode(s->session_id).value_or(std::vector<std::uint8_t>{});
    } else if (auto* o = std::get_if<proto::UdpOffer>(&*m); o != nullptr && !offer) {
      offer = *o;
      ready_();
    }
  }

  std::vector<std::uint8_t> session;
  std::optional<proto::UdpOffer> offer;

private:
  User user_;
  std::function<void()> ready_;
  std::unique_ptr<client::WsClient> ws_;
};

}

int main(int argc, char** argv) {
  if (argc != 8) {
    return 2;
  }
  const auto server = core::Ipv4::parse(argv[1]);
  auto secret_a = core::base64::decode(argv[5]);
  auto secret_b = core::base64::decode(argv[7]);
  auto loop = core::Loop::create();
  if (!server || !secret_a || !secret_b || !loop) {
    return 2;
  }
  core::Loop& lp = **loop;
  client::WsTarget target;
  target.host = server->str();
  target.sni = argv[2];
  target.ca_file = argv[3];
  const User a{argv[4], *secret_a};
  const User b{argv[6], *secret_b};

  // A token works once, so every try has a login of its own.
  auto comes_up = [&](bool others_session, bool others_secret) -> std::optional<bool> {
    std::optional<bool> up;
    core::Timer deadline(lp);
    deadline.start(std::chrono::seconds(6), [&] { lp.stop(); });
    std::unique_ptr<Login> first;
    std::unique_ptr<Login> second;
    client::QuicPath::Callbacks cb;
    cb.up = [&] {
      up = true;
      lp.stop();
    };
    cb.closed = [&] {
      up = false;
      lp.stop();
    };
    cb.failed = [&](core::Errc) {
      up = false;
      lp.stop();
    };
    cb.capsule = [](core::capsule::View) {};
    cb.datagram = [](std::span<const std::uint8_t>) {};
    cb.gone = [] {};
    client::QuicPath quic(lp, nullptr, std::move(cb));
    auto start = [&] {
      if (!first || !second || !first->offer || !second->offer) {
        return;
      }
      client::QuicLogin login;
      login.server = *server;
      login.sni = target.sni;
      login.ca_file = target.ca_file;
      login.session_id = others_session ? second->session : first->session;
      login.secret = others_secret ? b.secret : a.secret;
      if (!quic.start(*first->offer, login)) {
        lp.stop();
      }
    };
    first = std::make_unique<Login>(lp, target, *server, a, start);
    second = std::make_unique<Login>(lp, target, *server, b, start);
    lp.run();
    quic.close();
    return up;
  };
  auto say = [](const char* name, std::optional<bool> up) {
    std::printf("%s %s\n", name, !up ? "no answer" : *up ? "up" : "refused");
    return up;
  };
  const auto own = say("own", comes_up(false, false));
  const auto session = say("other_session", comes_up(true, true));
  const auto secret = say("other_secret", comes_up(false, true));
  return own == true && session == false && secret == false ? 0 : 1;
}
