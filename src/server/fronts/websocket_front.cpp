#include "server/fronts/websocket_front.hpp"

#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <App.h>
#include <openssl/ssl.h>

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "server/fronts/h2_link.hpp"
#include "server/server_core.hpp"
#include "server/sessions/logins.hpp"

namespace roommate::server {

namespace {

template <bool SSL>
class WsLink;

template <bool SSL>
struct SocketData {
  WsLink<SSL>* link = nullptr;
};

template <bool SSL>
using Ws = uWS::WebSocket<SSL, true, SocketData<SSL>>;

// HTTP/2 output goes out as binary messages of at most this size.
constexpr std::size_t message_chunk = 64 * 1024;

// The WebSocket carries one HTTP/2 session as a byte stream in binary messages, the same session
// REALITY carries in TLS: tunnel and TCP streams alike.
template <bool SSL>
class WsLink final : public H2Link {
public:
  WsLink(ServerCore& server, Ws<SSL>* ws) : H2Link(server, core::capsule::default_control_type), ws_(ws) {}

  void end() override {
    if (ws_ != nullptr) {
      ws_->end(4000);
    }
  }

  bool open() {
#ifdef TCP_NOTSENT_LOWAT
    if constexpr (SSL) {
      return start_h2();
    }
    const int fd = static_cast<int>(reinterpret_cast<std::intptr_t>(ws_->getNativeHandle()));
    const int lowat = core::h2::socket_unsent;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
#endif
    return start_h2();
  }

  void drained() { carrier_drained(); }

  // False: the peer broke the protocol and the socket is being closed.
  bool on_message(std::string_view msg, uWS::OpCode op) {
    if (failing_) {
      return false;
    }
    if (op != uWS::OpCode::BINARY || !feed(std::span(reinterpret_cast<const std::uint8_t*>(msg.data()), msg.size()))) {
      fail_now();
      return false;
    }
    return true;
  }

  // The socket is gone (uWS close callback): no more sends.
  void gone() {
    ws_ = nullptr;
    close_streams();
  }

private:
  void carrier_send(std::span<const std::uint8_t> out) override {
    while (ws_ != nullptr && !out.empty()) {
      const auto n = std::min(out.size(), message_chunk);
      ws_->send(std::string_view(reinterpret_cast<const char*>(out.data()), n), uWS::OpCode::BINARY);
      out = out.subspan(n);
    }
  }
  std::size_t carrier_queued() const override { return ws_ != nullptr ? ws_->getBufferedAmount() : 0; }
  bool carrier_usable() const override { return ws_ != nullptr && !failing_; }
  void carrier_fail() override { fail_now(); }

  void fail_now() {
    if (ws_ != nullptr && !failing_) {
      failing_ = true;
      ws_->end(1002);
    }
  }

  Ws<SSL>* ws_;
  bool failing_ = false;
};

class Listener {
public:
  virtual ~Listener() = default;
  virtual core::Status listen() = 0;
  virtual void close() = 0;
  virtual bool reload_certificate() = 0;
};

bool load_pair(SSL_CTX* ctx, const std::string& cert, const std::string& key) {
  return SSL_CTX_use_certificate_chain_file(ctx, cert.c_str()) == 1 &&
         SSL_CTX_use_PrivateKey_file(ctx, key.c_str(), SSL_FILETYPE_PEM) == 1 && SSL_CTX_check_private_key(ctx) == 1;
}

int select_http1(SSL*, const unsigned char** out, unsigned char* out_len, const unsigned char* in, unsigned in_len,
                 void*) {
  static constexpr unsigned char http1[] = {'h', 't', 't', 'p', '/', '1', '.', '1'};
  for (unsigned i = 0; i < in_len;) {
    const unsigned len = in[i];
    if (i + 1 + len > in_len) {
      break;
    }
    if (len == sizeof http1 && std::memcmp(in + i + 1, http1, len) == 0) {
      *out = in + i + 1;
      *out_len = static_cast<unsigned char>(len);
      return SSL_TLSEXT_ERR_OK;
    }
    i += 1 + len;
  }
  return SSL_TLSEXT_ERR_NOACK;
}

template <bool SSL>
class WsListener final : public Listener {
public:
  explicit WsListener(ServerCore& s) : server_(s), reaper_(s.loop()) {}

  ~WsListener() override {
    close();
    delete app_;
    uWS::Loop::get()->free();
  }

  core::Status listen() override {
    const auto& set = *server_.settings().websocket;
    uWS::Loop::get(server_.loop().native());
    if constexpr (SSL) {
      uWS::SocketContextOptions o{};
      o.cert_file_name = set.tls->cert_file.c_str();
      o.key_file_name = set.tls->key_file.c_str();
      app_ = new uWS::TemplatedApp<true>(o);
      if (app_->constructorFailed()) {
        return core::fail(core::Errc::tls);
      }
      auto* ctx = static_cast<SSL_CTX*>(app_->getNativeHandle());
      SSL_CTX_set_alpn_select_cb(ctx, select_http1, nullptr);
    } else {
      app_ = new uWS::TemplatedApp<false>();
    }
    typename uWS::TemplatedApp<SSL>::template WebSocketBehavior<SocketData<SSL>> b;
    b.compression = uWS::DISABLED;
    b.maxPayloadLength = server_.settings().max_message;
    b.idleTimeout = static_cast<unsigned short>(set.idle_timeout_s);
    // Never drop: the messages carry one HTTP/2 byte stream. The tunnel stops writing above
    // max_backpressure (H2Link::write_app); TCP streams are bounded by their flow-control windows.
    b.maxBackpressure = 0;
    b.closeOnBackpressureLimit = false;
    b.resetIdleTimeoutOnSend = false;
    b.sendPingsAutomatically = true;
    b.open = [this](Ws<SSL>* ws) {
      auto* l = new WsLink<SSL>(server_, ws);
      ws->getUserData()->link = l;
      sockets_.insert(ws);
      if (!l->open()) {
        ws->end(1011);
      }
    };
    b.message = [](Ws<SSL>* ws, std::string_view msg, uWS::OpCode op) {
      auto* l = ws->getUserData()->link;
      if (l == nullptr) {
        return;
      }
      (void)l->on_message(msg, op);
    };
    b.drain = [](Ws<SSL>* ws) {
      if (auto* l = ws->getUserData()->link) {
        l->drained();
      }
    };
    b.close = [this](Ws<SSL>* ws, int, std::string_view) { on_close(ws); };
    app_->template ws<SocketData<SSL>>(set.path, std::move(b));
    app_->any("/*", [](auto* res, auto*) { res->writeStatus("404 Not Found")->end(); });
    if (const auto& unix_path = set.unix_path; !unix_path.empty()) {
      (void)::unlink(unix_path.c_str());
      app_->listen([this](us_listen_socket_t* ls) { listen_socket_ = ls; }, unix_path);
      // The same reach as a loopback port: any local process, the web server included.
      if (listen_socket_ != nullptr) {
        (void)::chmod(unix_path.c_str(), 0666);
      }
    } else {
      app_->listen(set.listen.addr.str(), set.listen.port, [this](us_listen_socket_t* ls) { listen_socket_ = ls; });
      if (listen_socket_ != nullptr) {
        tune_listener();
      }
    }
    if (listen_socket_ == nullptr) {
      return core::fail(core::Errc::socket);
    }
    return {};
  }

  void close() override {
    if (listen_socket_ != nullptr) {
      us_listen_socket_close(SSL, listen_socket_);
      listen_socket_ = nullptr;
    }
    auto open = sockets_;
    for (auto* ws : open) {
      ws->close();
    }
  }

  bool reload_certificate() override {
    if constexpr (SSL) {
      const auto& tls = *server_.settings().websocket->tls;
      bssl::UniquePtr<SSL_CTX> check(SSL_CTX_new(TLS_method()));
      if (!check || !load_pair(check.get(), tls.cert_file, tls.key_file)) {
        return false;
      }
      return load_pair(static_cast<SSL_CTX*>(app_->getNativeHandle()), tls.cert_file, tls.key_file);
    } else {
      return true;
    }
  }

private:
  // Accepted sockets inherit both: BBR keeps speed up on lossy paths, and unsent bytes wait in the
  // HTTP/2 session, where the tunnel goes first.
  void tune_listener() {
    const int fd = static_cast<int>(reinterpret_cast<std::intptr_t>(
        us_socket_get_native_handle(0, reinterpret_cast<us_socket_t*>(listen_socket_))));
#ifdef TCP_CONGESTION
    if (const auto& cc = server_.settings().websocket->congestion; !cc.empty()) {
      if (::setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, cc.data(), static_cast<socklen_t>(cc.size())) != 0) {
        server_.log(log::Level::warn, log::Event::congestion_unavailable, {});
      }
    }
#endif
#ifdef TCP_NOTSENT_LOWAT
    const int lowat = core::h2::socket_unsent;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
#endif
  }

  void on_close(Ws<SSL>* ws) {
    sockets_.erase(ws);
    auto* d = ws->getUserData();
    if (d->link == nullptr) {
      return;
    }
    WsLink<SSL>* l = d->link;
    d->link = nullptr;
    l->gone();
    server_.logins().on_close(*l);
    dead_.emplace_back(l);
    reaper_.start(std::chrono::milliseconds{0}, [this] { dead_.clear(); });
  }

  ServerCore& server_;
  uWS::TemplatedApp<SSL>* app_ = nullptr;
  us_listen_socket_t* listen_socket_ = nullptr;
  std::set<Ws<SSL>*> sockets_;
  // Links whose socket closed. uWS may close a socket inside one of our own calls (end() from a
  // login reply, deep inside the HTTP/2 session), so a link is deleted on the next loop turn.
  std::vector<std::unique_ptr<WsLink<SSL>>> dead_;
  core::Timer reaper_;
};

}

struct WebSocketFront::Impl {
  std::unique_ptr<Listener> listener;
};

WebSocketFront::WebSocketFront(ServerCore& server) : impl_(std::make_unique<Impl>()) {
  if (server.settings().websocket->tls) {
    impl_->listener = std::make_unique<WsListener<true>>(server);
  } else {
    impl_->listener = std::make_unique<WsListener<false>>(server);
  }
}

WebSocketFront::~WebSocketFront() = default;

core::Status WebSocketFront::listen() { return impl_->listener->listen(); }

void WebSocketFront::close() { impl_->listener->close(); }

bool WebSocketFront::reload_certificate() { return impl_->listener->reload_certificate(); }

}
