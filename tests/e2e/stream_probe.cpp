// e2e helper: logs in over REALITY and opens TCP streams (HTTP/2 CONNECT host:port) without a
// TUN, to test the server side before the client has a stream data path.
//
//   stream_probe SERVER SNI PUB SHORT_ID TOKEN SECRET status TARGET...      one line "TARGET STATUS" each
//   stream_probe SERVER SNI PUB SHORT_ID TOKEN SECRET get TARGET PATH       "STATUS BYTES SHA256" of the body
//   stream_probe SERVER SNI PUB SHORT_ID TOKEN SECRET many N TARGET PATH    one "STATUS BYTES SHA256" per stream
//   stream_probe SERVER SNI PUB SHORT_ID TOKEN SECRET hold N TARGET         "ok A refused B" with streams held
//   stream_probe SERVER SNI PUB SHORT_ID TOKEN SECRET stay SECONDS          "connected", then stays logged in
//
// The first line is always "streams true|false" from the login reply. Exit 3 if the login fails, 4 on
// timeout.

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "client/connection/ws_client.hpp"
#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "core/io/loop.hpp"
#include "core/io/streams.hpp"
#include "core/reality/reality.hpp"
#include "core/wire/auth.hpp"
#include "core/wire/proto.hpp"

using namespace roommate;
namespace proto = core::proto;

namespace {

struct Get {
  int status = 0;
  std::vector<std::uint8_t> data;
  bool done = false;
};

}

int main(int argc, char** argv) {
  if (argc < 9) {
    return 2;
  }
  const auto server = core::Ipv4::parse(argv[1]);
  const std::string sni = argv[2];
  auto pub = core::base64::decode(argv[3]);
  const std::string sid_hex = argv[4];
  const std::string token = argv[5];
  auto secret = core::base64::decode(argv[6]);
  const std::string cmd = argv[7];
  std::vector<std::string> args(argv + 8, argv + argc);
  if (!server || !pub || pub->size() != 32 || !secret || !core::reality::parse_short_id(sid_hex)) {
    return 2;
  }
  client::RealityTarget rt;
  std::copy(pub->begin(), pub->end(), rt.server_pub.begin());
  rt.short_id = *core::reality::parse_short_id(sid_hex);
  auto loop = core::Loop::create();
  if (!loop) {
    return 2;
  }
  core::Loop& lp = **loop;
  int rc = 4;
  core::Timer deadline(lp);
  deadline.start(std::chrono::seconds(20), [&] { lp.stop(); });

  client::WsTarget target;
  target.host = server->str();
  target.sni = sni;
  target.reality = rt;
  if (const char* port = std::getenv("PROBE_PORT")) {
    target.port = static_cast<std::uint16_t>(std::atoi(port));
  }
  std::unique_ptr<client::WsClient> ws;

  std::map<core::StreamId, std::size_t> index;
  std::vector<Get> gets;
  std::size_t finished = 0;
  std::string request;
  auto finish_one = [&](std::size_t i) {
    if (!gets[i].done) {
      gets[i].done = true;
      ++finished;
    }
    if (finished == gets.size()) {
      rc = 0;
      if (cmd == "status") {
        for (std::size_t k = 0; k < gets.size(); ++k) {
          std::printf("%s %d\n", args[k].c_str(), gets[k].status);
        }
      } else if (cmd == "get" || cmd == "many") {
        for (auto& g : gets) {
          const std::string text(g.data.begin(), g.data.end());
          const auto head = text.find("\r\n\r\n");
          const auto body =
              head == std::string::npos ? std::span<const std::uint8_t>{} : std::span(g.data).subspan(head + 4);
          std::printf("%d %zu %s\n", g.status, body.size(), core::hex_encode(core::crypto::sha256(body)).c_str());
        }
      }
      lp.stop();
    }
  };
  auto open_all = [&](const std::vector<std::string>& targets) {
    gets.resize(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
      auto id = ws->streams()->open(targets[i]);
      if (!id) {
        gets[i].status = -1;
        finish_one(i);
        continue;
      }
      index[*id] = i;
      if (!request.empty()) {
        ws->streams()->write(*id, core::crypto::bytes(request));
        ws->streams()->finish(*id);
      }
    }
  };
  core::Timer stay(lp);
  auto run_command = [&] {
    if (cmd == "stay") {
      std::printf("connected\n");
      std::fflush(stdout);
      stay.start(std::chrono::seconds(std::atoi(args[0].c_str())), [&] {
        rc = 0;
        lp.stop();
      });
      return;
    }
    if (cmd == "status") {
      open_all(args);
    } else if (cmd == "get" && args.size() == 2) {
      request = "GET " + args[1] + " HTTP/1.0\r\nHost: probe\r\n\r\n";
      open_all({args[0]});
    } else if ((cmd == "many" || cmd == "hold") && args.size() >= 2) {
      const int n = std::atoi(args[0].c_str());
      if (cmd == "many" && args.size() == 3) {
        request = "GET " + args[2] + " HTTP/1.0\r\nHost: probe\r\n\r\n";
      }
      open_all(std::vector<std::string>(static_cast<std::size_t>(n), args[1]));
    } else {
      rc = 2;
      lp.stop();
    }
  };

  client::WsClient::Callbacks cb;
  core::StreamHandlers handlers;
  cb.on_open = [&] {
    ws->streams()->set_handlers(handlers);
    ws->send_text(proto::encode(proto::Connect{token, std::nullopt}));
  };
  cb.on_text = [&](std::string_view text) {
    auto m = proto::decode(text);
    if (!m) {
      return;
    }
    if (auto* c = std::get_if<proto::Challenge>(&*m)) {
      auto nonce = core::base64::decode(c->nonce);
      if (!nonce) {
        return;
      }
      ws->send_text(
          proto::encode(proto::Auth{core::base64::encode(core::auth::login_proof(*secret, *nonce, token), true)}));
    } else if (auto* s = std::get_if<proto::SessionInfo>(&*m)) {
      std::printf("streams %s\n", s->streams ? "true" : "false");
      run_command();
    } else if (auto* e = std::get_if<proto::ErrorMessage>(&*m)) {
      std::printf("error %u\n", static_cast<unsigned>(e->code));
      rc = 3;
      lp.stop();
    }
  };
  cb.on_close = [&](client::WsClose, int) { lp.stop(); };
  ws = std::make_unique<client::WsClient>(lp, target, std::move(cb));

  handlers.on_response = [&](core::StreamId id, int status) {
    auto it = index.find(id);
    if (it == index.end()) {
      return;
    }
    gets[it->second].status = status;
    if (cmd == "status" || status != 200) {
      finish_one(it->second);
    } else if (cmd == "hold") {
      finish_one(it->second);
      if (finished == gets.size()) {
        int ok = 0;
        for (auto& g : gets) {
          ok += g.status == 200 ? 1 : 0;
        }
        std::printf("ok %d refused %zu\n", ok, gets.size() - static_cast<std::size_t>(ok));
      }
    }
  };
  handlers.on_data = [&](core::StreamId id, std::span<const std::uint8_t> d) {
    if (auto it = index.find(id); it != index.end()) {
      gets[it->second].data.insert(gets[it->second].data.end(), d.begin(), d.end());
    }
    ws->streams()->consumed(id, d.size());
  };
  handlers.on_closed = [&](core::StreamId id) {
    if (auto it = index.find(id); it != index.end()) {
      finish_one(it->second);
    }
  };
  if (!ws->connect(*server)) {
    return 2;
  }
  lp.run();
  std::fflush(stdout);
  ws.reset();
  return rc;
}
