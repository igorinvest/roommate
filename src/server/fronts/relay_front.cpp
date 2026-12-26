#include "server/fronts/relay_front.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <map>
#include <string>
#include <vector>

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include "core/h2/h2.hpp"
#include "core/io/tcp.hpp"
#include "server/fronts/certificate_files.hpp"
#include "server/fronts/shared_port.hpp"
#include "server/fronts/stranger_page.hpp"
#include "server/server_core.hpp"
#include "server/sessions/logins.hpp"
#include "server/sessions/relay_users.hpp"
#include "server/stream_relay.hpp"

namespace roommate::server {

using log::Event;
using log::Field;
using log::Level;

namespace {

constexpr std::chrono::seconds check_every{15};
// How long a connection without streams stays open. A browser keeps its connection for the next page.
constexpr std::chrono::seconds stranger_idle{75};
constexpr std::chrono::seconds user_idle{600};
// Where a user's browser extension asks which sites the relay serves, with the same key in `authorization`.
constexpr std::string_view sites_path = "/sites";
constexpr unsigned max_connections = 64;  // of one user at once
constexpr std::size_t max_request = 16384;
constexpr std::chrono::hours certificate_check{24};
// Certificates are usually renewed a month before they end, so by now something is wrong.
constexpr int warn_days = 14;

int choose_protocol(SSL*, const std::uint8_t** out, std::uint8_t* out_len, const std::uint8_t* in, unsigned in_len,
                    void*) {
  static constexpr std::uint8_t ours[] = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
  std::uint8_t* chosen = nullptr;
  if (SSL_select_next_proto(&chosen, out_len, ours, sizeof ours, in, in_len) != OPENSSL_NPN_NEGOTIATED) {
    return SSL_TLSEXT_ERR_NOACK;
  }
  *out = chosen;
  return SSL_TLSEXT_ERR_OK;
}

// "name:port" without the port, in lower case.
std::string host_of(std::string_view authority) {
  std::string host(authority.substr(0, authority.rfind(':')));
  for (char& c : host) {
    c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  }
  return host;
}

}

class RelayConn;

struct RelayFront::Impl {
  Impl(ServerCore& s, const RelaySettings& c, std::function<void(int)> websocket);
  ~Impl();

  void take(int fd);
  void retire(RelayConn* c);
  void close();
  void check_certificate();

  ServerCore& server;
  const RelaySettings& cfg;
  SharedPort port;
  bssl::UniquePtr<SSL_CTX> ctx;
  std::map<RelayConn*, std::unique_ptr<RelayConn>> conns;
  std::vector<std::unique_ptr<RelayConn>> retired;
  core::Timer reaper;
  core::Timer certificate_timer;
  std::array<char, 65536> rbuf{};
  std::array<std::uint8_t, 65536> plain{};
};

// One connection to the relay port: a browser of a user, or a stranger.
class RelayConn {
public:
  RelayConn(RelayFront::Impl& f, std::unique_ptr<core::TcpStream> client)
      : f_(f), client_(std::move(client)), timer_(f.server.loop()), busy_at_(f.server.loop().now()) {}

  bool start() {
    ssl_.reset(SSL_new(f_.ctx.get()));
    if (!ssl_) {
      return false;
    }
    SSL_set_bio(ssl_.get(), BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
    SSL_set_accept_state(ssl_.get());
    timer_.start(check_every, check_every, [this] { on_timer(); });
    client_->read({.data = [this](std::span<const std::uint8_t> d) { on_client(d); }, .end = [this](int) { close(); }},
                  f_.rbuf);
    return true;
  }

  // The user whose key came first on this connection; null before that.
  RelayUsers::User* user() const noexcept { return user_; }

  void close() {
    if (closed_) {
      return;
    }
    closed_ = true;
    if (streams_) {
      streams_->close_all();
    }
    if (user_ != nullptr) {
      --user_->connections;
    }
    client_.reset();
    timer_.stop();
    f_.retire(this);
  }

private:
  void on_timer() {
    if (leaving_) {
      close();
      return;
    }
    const auto now = f_.server.loop().now();
    if (streams_ && streams_->open() > 0) {
      busy_at_ = now;
      return;
    }
    const auto idle = user_ != nullptr ? user_idle : stranger_idle;
    if (SSL_in_init(ssl_.get()) || now - busy_at_ > idle) {
      if (h2_) {
        h2_->goaway();
      }
      finish();
    }
  }

  void on_client(std::span<const std::uint8_t> d) {
    if (leaving_) {
      return;
    }
    BIO_write(SSL_get_rbio(ssl_.get()), d.data(), static_cast<int>(d.size()));
    if (SSL_in_init(ssl_.get()) && !handshake()) {
      return;
    }
    while (!closed_ && !leaving_) {
      const int n = SSL_read(ssl_.get(), f_.plain.data(), static_cast<int>(f_.plain.size()));
      if (n <= 0) {
        if (SSL_get_error(ssl_.get(), n) != SSL_ERROR_WANT_READ) {
          flush();
          close();
          return;
        }
        break;
      }
      const auto bytes = std::span<const std::uint8_t>(f_.plain.data(), static_cast<std::size_t>(n));
      if (h2_) {
        if (!h2_->feed(bytes)) {
          flush();
          close();
          return;
        }
      } else {
        on_text(bytes);
      }
    }
    flush();
  }

  // True once it is done.
  bool handshake() {
    const int r = SSL_do_handshake(ssl_.get());
    flush();
    if (r != 1) {
      if (SSL_get_error(ssl_.get(), r) != SSL_ERROR_WANT_READ) {
        close();
      }
      return false;
    }
    const std::uint8_t* chosen = nullptr;
    unsigned size = 0;
    SSL_get0_alpn_selected(ssl_.get(), &chosen, &size);
    if (std::string_view(reinterpret_cast<const char*>(chosen), size) == "h2" && !start_h2()) {
      close();
      return false;
    }
    return !closed_;
  }

  bool start_h2() {
    core::h2::Http2Callbacks cb;
    cb.send = [this](std::span<const std::uint8_t> out) { send(out); };
    cb.send_room = [this]() -> std::size_t {
      const auto queued = client_ ? client_->queued() : 0;
      return queued < core::h2::carrier_backlog ? core::h2::carrier_backlog - queued : 0;
    };
    cb.on_end = [this] { finish(); };
    cb.on_plain_request = [this](core::StreamId id, const core::h2::Http2Request& r) { on_request(id, r); };
    auto session = core::h2::Http2Session::server(std::move(cb));
    if (!session) {
      return false;
    }
    h2_ = std::move(*session);
    streams_ = std::make_unique<StreamRelay>(
        f_.server, [this]() -> StreamUser* { return user_; }, StreamRelay::Accepts::names);
    streams_->bind(*h2_);
    return true;
  }

  void on_request(core::StreamId id, const core::h2::Http2Request& r) {
    busy_at_ = f_.server.loop().now();
    if (r.method != "CONNECT" || !r.protocol.empty()) {
      if (r.method == "GET" && r.path == sites_path && sign_in(r.authorization)) {
        auto list = f_.server.relay_users().sites();
        h2_->answer(id, {200,
                         {{"content-type", "application/json"},
                          {"cache-control", "no-store"},
                          {"content-length", std::to_string(list.size())}},
                         std::move(list)});
      } else {
        answer_stranger(id, r.method);
      }
      return;
    }
    const bool secret_host = host_of(r.authority) == f_.cfg.sign_in_host;
    if (r.proxy_authorization.empty() && secret_host) {
      // Only here, or the answer would tell everybody that this is a proxy.
      h2_->answer(id, {407, {{"proxy-authenticate", "Basic realm=\"\""}, {"content-length", "0"}}, {}});
      return;
    }
    if (!sign_in(r.proxy_authorization)) {
      answer_stranger(id, r.method);
      return;
    }
    if (secret_host) {
      // There is no such site. The key was right, so the browser keeps it for the next requests.
      h2_->refuse(id, http_status(StreamRefusal::name));
      return;
    }
    streams_->connect(id, r.authority);
  }

  // Every CONNECT carries the key, and each one is checked. A connection stays with the user it first had.
  bool sign_in(std::string_view header) {
    if (header.empty()) {
      return false;
    }
    auto* found = f_.server.relay_users().sign_in(header, f_.cfg.key);
    if (found == nullptr || (user_ != nullptr && user_ != found)) {
      f_.server.counters().logins_rejected.add();
      f_.server.log(Level::info, Event::login_rejected, {{Field::reason, LoginFailure::relay_key}});
      return false;
    }
    if (user_ == nullptr) {
      if (found->connections >= max_connections) {
        f_.server.log(Level::warn, Event::device_limit, {{Field::name, found->user_id}});
        return false;
      }
      user_ = found;
      ++user_->connections;
      f_.server.counters().logins_ok.add();
    }
    return true;
  }

  void answer_stranger(core::StreamId id, std::string_view method) {
    auto page = stranger_page(method);
    h2_->answer(id, {page.status,
                     {{"server", std::string(stranger_server)},
                      {"date", http_date()},
                      {"content-type", std::string(stranger_type)},
                      {"content-length", std::to_string(page.body.size())}},
                     std::move(page.body)});
  }

  // A visitor who speaks HTTP/1.1. Nobody signs in this way.
  void on_text(std::span<const std::uint8_t> bytes) {
    request_.append(bytes.begin(), bytes.end());
    if (request_.find("\r\n\r\n") == std::string::npos) {
      if (request_.size() > max_request) {
        finish();
      }
      return;
    }
    const auto method = request_.substr(0, request_.find(' '));
    const auto page = stranger_page(method);
    const auto text = "HTTP/1.1 " + std::to_string(page.status) + " " + std::string(page.reason) +
                      "\r\nServer: " + std::string(stranger_server) + "\r\nDate: " + http_date() +
                      "\r\nContent-Type: " + std::string(stranger_type) +
                      "\r\nContent-Length: " + std::to_string(page.body.size()) + "\r\nConnection: close\r\n\r\n" +
                      (method == "HEAD" ? std::string() : page.body);
    send(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    finish();
  }

  void send(std::span<const std::uint8_t> out) {
    if (!closed_ && !leaving_ && SSL_write(ssl_.get(), out.data(), static_cast<int>(out.size())) > 0) {
      flush();
    }
  }

  void flush() {
    if (closed_ || leaving_) {
      return;
    }
    BIO* out = SSL_get_wbio(ssl_.get());
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    if (BIO_mem_contents(out, &data, &size) != 1 || size == 0) {
      return;
    }
    const bool queued = client_->write(std::span(data, size), [this](int status) {
      if (status < 0) {
        close();
      } else if (h2_ && !leaving_ && client_->queued() < core::h2::carrier_backlog / 2) {
        h2_->resume();
      }
    });
    (void)BIO_reset(out);
    if (!queued) {
      close();
    }
  }

  // Closes when everything written has gone out.
  void finish() {
    if (closed_ || leaving_) {
      return;
    }
    SSL_shutdown(ssl_.get());
    flush();
    if (closed_) {
      return;
    }
    leaving_ = true;
    if (!client_->shutdown([this](int) { close(); })) {
      close();
    }
  }

  RelayFront::Impl& f_;
  std::unique_ptr<core::TcpStream> client_;
  bssl::UniquePtr<SSL> ssl_;
  core::Timer timer_;
  std::chrono::milliseconds busy_at_;
  std::string request_;
  RelayUsers::User* user_ = nullptr;
  std::unique_ptr<core::h2::Http2Session> h2_;
  std::unique_ptr<StreamRelay> streams_;
  bool leaving_ = false;
  bool closed_ = false;
};

RelayFront::Impl::Impl(ServerCore& s, const RelaySettings& c, std::function<void(int)> websocket)
    : server(s),
      cfg(c),
      port(
          s, [this](int fd) { take(fd); }, websocket ? std::move(websocket) : [this](int fd) { take(fd); }),
      reaper(s.loop()),
      certificate_timer(s.loop()) {}

RelayFront::Impl::~Impl() = default;

void RelayFront::Impl::take(int fd) {
  auto client = core::TcpStream::adopt(server.loop(), fd);
  if (!client) {
    return;
  }
  auto owned = std::make_unique<RelayConn>(*this, std::move(*client));
  RelayConn* c = owned.get();
  if (c->start()) {
    conns.emplace(c, std::move(owned));
  }
}

// A connection may end inside a call of its own, so it is deleted on the next turn of the loop.
void RelayFront::Impl::retire(RelayConn* c) {
  auto it = conns.find(c);
  if (it == conns.end()) {
    return;
  }
  retired.push_back(std::move(it->second));
  conns.erase(it);
  reaper.start(std::chrono::milliseconds{0}, [this] { retired.clear(); });
}

void RelayFront::Impl::close() {
  certificate_timer.stop();
  port.close();
  while (!conns.empty()) {
    conns.begin()->first->close();
  }
}

void RelayFront::Impl::check_certificate() {
  const X509* leaf = SSL_CTX_get0_certificate(ctx.get());
  std::int64_t end = 0;
  if (leaf == nullptr || ASN1_TIME_to_posix(X509_get0_notAfter(leaf), &end) != 1) {
    return;
  }
  const auto left = end - static_cast<std::int64_t>(std::time(nullptr));
  if (left < warn_days * std::int64_t{86400}) {
    server.log(Level::warn, Event::certificate_ends, {{Field::days, std::max<std::int64_t>(left, 0) / 86400}});
  }
}

RelayFront::RelayFront(ServerCore& server, const RelaySettings& settings, std::function<void(int)> websocket)
    : impl_(std::make_unique<Impl>(server, settings, std::move(websocket))) {}

RelayFront::~RelayFront() { close(); }

core::Status RelayFront::listen() {
  auto& f = *impl_;
  f.ctx.reset(SSL_CTX_new(TLS_method()));
  if (!f.ctx || SSL_CTX_set_min_proto_version(f.ctx.get(), TLS1_2_VERSION) != 1 ||
      !load_certificate(f.ctx.get(), f.cfg.tls)) {
    return core::fail(core::Errc::tls);
  }
  SSL_CTX_set_alpn_select_cb(f.ctx.get(), choose_protocol, nullptr);
  if (auto s = f.port.listen(f.cfg.listen, f.cfg.congestion); !s) {
    return s;
  }
  f.certificate_timer.start(std::chrono::milliseconds{0}, certificate_check, [&f] { f.check_certificate(); });
  return {};
}

void RelayFront::close() { impl_->close(); }

bool RelayFront::reload_certificate() {
  if (!replace_certificate(impl_->ctx.get(), impl_->cfg.tls)) {
    return false;
  }
  impl_->check_certificate();
  return true;
}

std::size_t RelayFront::users_changed() {
  std::vector<RelayConn*> gone;
  for (const auto& [c, owned] : impl_->conns) {
    if (c->user() != nullptr && !impl_->server.relay_users().active(*c->user())) {
      gone.push_back(c);
    }
  }
  for (RelayConn* c : gone) {
    impl_->server.log(Level::info, Event::session_revoked, {{Field::name, c->user()->user_id}});
    c->close();
  }
  return gone.size();
}

}
