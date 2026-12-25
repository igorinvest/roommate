#include "server/fronts/reality_front.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>
#include <uv.h>

#include "server/fronts/h2_link.hpp"
#include "core/reality/hello.hpp"
#include "core/reality/reality.hpp"
#include "core/io/tcp.hpp"
#include "server/fronts/reality_probe.hpp"

namespace roommate::server {

using log::Event;
using log::Field;
using log::Level;
namespace hello = core::hello;
namespace reality = core::reality;

namespace {

constexpr std::size_t sniff_limit = hello::max_hello + 4096;
constexpr std::size_t pending_limit = 1u << 20;
constexpr std::size_t high_water = 1u << 20;
constexpr std::size_t low_water = 256u << 10;
constexpr auto target_cache = std::chrono::minutes(5);

enum class Why : std::int64_t {
  not_hello = 1,
  timeout = 2,
  server_name = 3,
  shape = 4,
  auth = 5,
  short_id = 6,
  time = 7,
  replay = 8,
  too_large = 9,
};

enum class UpstreamFailure : std::int64_t {
  resolve_start = 1,
  resolve = 2,
  connect_start = 3,
  connect = 4,
  probe = 5,
};

std::size_t queued(const std::unique_ptr<core::TcpStream>& t) { return t ? t->queued() : 0; }

core::Address address_of(const sockaddr_storage& ss) {
  const socklen_t len = ss.ss_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
  return core::Address::from(reinterpret_cast<const sockaddr*>(&ss), len);
}

}

class RConn;

struct RealityFront::Impl {
  Shard& shard;
  RealitySettings cfg;
  std::unique_ptr<core::TcpListener> listener;
  bssl::UniquePtr<SSL_CTX> ctx;
  std::shared_ptr<const reality::CertKey> cert = std::make_shared<reality::CertKey>();
  std::size_t cert_target = 0;
  std::vector<std::uint8_t> alpn{2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
  std::vector<std::uint16_t> groups{SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519};
  std::unique_ptr<core::Timer> probe_timer;
  bool probing = false;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  reality::ReplayCache replay;
  std::array<char, 65536> rbuf{};
  std::array<std::uint8_t, 65536> plain{};
  std::optional<sockaddr_storage> target;
  std::chrono::steady_clock::time_point resolved_at{};
  std::map<RConn*, std::unique_ptr<RConn>> conns;
  std::vector<std::unique_ptr<RConn>> retired;
  core::Timer reaper;

  Impl(Shard& s, RealitySettings c);
  ~Impl();

  void on_accept();
  void retire(RConn* c);
  void close();
  void probe();
  void mirror(const TargetProfile& t, std::shared_ptr<const reality::CertKey> key);
};

class RConn final : public H2Link {
public:
  enum class Mode : std::uint8_t { sniff, connecting, relay, tls, closing };

  explicit RConn(RealityFront::Impl& f)
      : H2Link(f.shard, f.cfg.control_type), f_(f), timer_(f.shard.loop()) {}

  ~RConn() override {
    if (ssl_ != nullptr) {
      SSL_free(ssl_);
    }
  }

  bool can_use_quic() const override { return false; }

  bool start(core::TcpListener& listener) {
    auto accepted = core::TcpStream::accept(f_.shard.loop(), listener);
    if (!accepted) {
      return false;
    }
    client_ = std::move(*accepted);
    timer_.start(std::chrono::milliseconds(f_.cfg.hello_timeout_ms), [this] { on_timer(); });
    client_->read({.data = [this](std::span<const std::uint8_t> d) { on_client(d); },
                   .end = [this](int status) { on_eof(true, status == UV_EOF); }},
                  f_.rbuf);
    return true;
  }

  void end() override {
    if (mode_ != Mode::tls) {
      return;
    }
    SSL_shutdown(ssl_);
    flush_tls();
    graceful_close();
  }

  void close_all() {
    if (mode_ == Mode::closing) {
      return;
    }
    const bool was_tls = mode_ == Mode::tls;
    mode_ = Mode::closing;
    close_streams();
    if (was_tls) {
      f_.shard.logins().on_close(*this);
    }
    client_.reset();
    upstream_.reset();
    timer_.stop();
    f_.retire(this);
  }

private:
  void write_to(const std::unique_ptr<core::TcpStream>& t, std::span<const std::uint8_t> d) {
    if (d.empty() || mode_ == Mode::closing || !t) {
      return;
    }
    const bool queued = t->write(d, [this](int status) {
      if (status < 0) {
        close_all();
        return;
      }
      on_written();
    });
    if (!queued) {
      close_all();
    }
  }

  void on_written() {
    if (mode_ == Mode::tls) {
      carrier_drained();
      return;
    }
    if (mode_ != Mode::relay) {
      return;
    }
    if (client_paused_ && queued(upstream_) < low_water) {
      client_paused_ = false;
      client_->resume();
    }
    if (upstream_paused_ && queued(client_) < low_water) {
      upstream_paused_ = false;
      upstream_->resume();
    }
  }

  void on_timer() {
    if (mode_ == Mode::sniff) {
      relay(Why::timeout);
    } else if (mode_ == Mode::tls && state != ConnState::tunnel) {
      close_all();
    }
  }

  void on_client(std::span<const std::uint8_t> d) {
    switch (mode_) {
      case Mode::sniff: {
        pending_.insert(pending_.end(), d.begin(), d.end());
        auto p = hello::parse(pending_);
        if (p.status == hello::Status::need_more) {
          if (pending_.size() > sniff_limit) {
            relay(Why::too_large);
          }
          return;
        }
        if (p.status == hello::Status::invalid) {
          relay(Why::not_hello);
          return;
        }
        decide(p.hello);
        return;
      }
      case Mode::connecting:
        pending_.insert(pending_.end(), d.begin(), d.end());
        if (pending_.size() > pending_limit) {
          close_all();
        }
        return;
      case Mode::relay:
        write_to(upstream_, d);
        if (mode_ == Mode::relay && queued(upstream_) > high_water) {
          client_->pause();
          client_paused_ = true;
        }
        return;
      case Mode::tls:
        BIO_write(SSL_get_rbio(ssl_), d.data(), static_cast<int>(d.size()));
        drive_tls();
        return;
      case Mode::closing:
        return;
    }
  }

  void on_upstream(std::span<const std::uint8_t> d) {
    if (mode_ != Mode::relay) {
      return;
    }
    write_to(client_, d);
    if (mode_ == Mode::relay && queued(client_) > high_water) {
      upstream_->pause();
      upstream_paused_ = true;
    }
  }

  void on_eof(bool from_client, bool clean) {
    if (clean && from_client && (mode_ == Mode::sniff || mode_ == Mode::connecting) && !pending_.empty()) {
      client_eof_ = true;
      if (mode_ == Mode::sniff) {
        relay(Why::not_hello);
      }
      return;
    }
    if (mode_ != Mode::relay || !clean) {
      close_all();
      return;
    }
    (from_client ? client_eof_ : upstream_eof_) = true;
    if (client_eof_ && upstream_eof_) {
      close_all();
      return;
    }
    (void)(from_client ? upstream_ : client_)->shutdown();
  }

  std::optional<reality::Secrets> authorize(const hello::ClientHello& h, Why& why) {
    const auto& names = f_.cfg.server_names;
    if (!names.empty() && std::find(names.begin(), names.end(), h.sni) == names.end()) {
      why = Why::server_name;
      return std::nullopt;
    }
    if (!h.tls13 || !h.x25519 || h.session_id.size() != 32) {
      why = Why::shape;
      return std::nullopt;
    }
    auto secrets = reality::derive(f_.cfg.private_key, *h.x25519, *h.x25519);
    auto stamp = secrets ? reality::open(*secrets, *h.x25519, h.session_id) : std::nullopt;
    if (!stamp || stamp->version != reality::stamp_version) {
      why = Why::auth;
      return std::nullopt;
    }
    const auto& ids = f_.cfg.short_ids;
    if (std::find(ids.begin(), ids.end(), stamp->short_id) == ids.end()) {
      why = Why::short_id;
      return std::nullopt;
    }
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto diff = now - static_cast<std::int64_t>(stamp->time);
    if (diff > static_cast<std::int64_t>(f_.cfg.max_time_diff_s) ||
        -diff > static_cast<std::int64_t>(f_.cfg.max_time_diff_s)) {
      why = Why::time;
      return std::nullopt;
    }
    reality::SessionIdBytes sid{};
    std::copy(h.session_id.begin(), h.session_id.end(), sid.begin());
    if (!f_.replay.insert(sid, std::chrono::steady_clock::now())) {
      why = Why::replay;
      return std::nullopt;
    }
    return secrets;
  }

  void decide(const hello::ClientHello& h) {
    Why why = Why::auth;
    auto secrets = authorize(h, why);
    if (!secrets) {
      relay(why);
      return;
    }
    start_tls(h, *secrets);
  }

  void start_tls(const hello::ClientHello& h, const reality::Secrets& secrets) {
    ssl_ = SSL_new(f_.ctx.get());
    const auto cert = f_.cert;
    const auto der = cert->issue(h.sni, secrets, f_.cert_target);
    const auto& key = cert->private_der();
    if (ssl_ == nullptr || der.empty() || SSL_use_certificate_ASN1(ssl_, der.data(), der.size()) != 1 ||
        SSL_use_PrivateKey_ASN1(cert->pkey_type(), ssl_, key.data(), key.size()) != 1 ||
        SSL_set1_group_ids(ssl_, f_.groups.data(), f_.groups.size()) != 1) {
      close_all();
      return;
    }
    SSL_set_bio(ssl_, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
    SSL_set_accept_state(ssl_);
    mode_ = Mode::tls;
    f_.shard.counters().reality_accepted.fetch_add(1, std::memory_order_relaxed);
    f_.shard.log(Level::debug, Event::reality_accepted, {});
    timer_.start(std::chrono::milliseconds(f_.cfg.handshake_timeout_ms), [this] { on_timer(); });
    BIO_write(SSL_get_rbio(ssl_), pending_.data(), static_cast<int>(pending_.size()));
    pending_.clear();
    pending_.shrink_to_fit();
    drive_tls();
  }

  void drive_tls() {
    if (!SSL_is_init_finished(ssl_)) {
      const int r = SSL_do_handshake(ssl_);
      if (r != 1) {
        const int e = SSL_get_error(ssl_, r);
        flush_tls();
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
          close_all();
        }
        return;
      }
    }
    if (!h2_started() && !start_h2()) {
      close_all();
      return;
    }
    while (mode_ == Mode::tls) {
      const int n = SSL_read(ssl_, f_.plain.data(), static_cast<int>(f_.plain.size()));
      if (n <= 0) {
        const int e = SSL_get_error(ssl_, n);
        if (e != SSL_ERROR_WANT_READ) {
          flush_tls();
          close_all();
          return;
        }
        break;
      }
      if (!feed(std::span(f_.plain.data(), static_cast<std::size_t>(n))) && mode_ == Mode::tls) {
        flush_tls();
        close_all();
        return;
      }
    }
    flush_tls();
  }

  void carrier_send(std::span<const std::uint8_t> out) override {
    if (mode_ == Mode::tls && SSL_write(ssl_, out.data(), static_cast<int>(out.size())) > 0) {
      flush_tls();
    }
  }
  std::size_t carrier_queued() const override { return queued(client_); }
  bool carrier_usable() const override { return mode_ == Mode::tls && !closing_after_write_; }
  void carrier_fail() override { close_all(); }

  void flush_tls() {
    if (ssl_ == nullptr || mode_ == Mode::closing) {
      return;
    }
    BIO* w = SSL_get_wbio(ssl_);
    const std::uint8_t* data = nullptr;
    std::size_t len = 0;
    if (BIO_mem_contents(w, &data, &len) == 1 && len > 0) {
      write_to(client_, std::span(data, len));
      (void)BIO_reset(w);
    }
  }

  void graceful_close() {
    if (closing_after_write_ || mode_ == Mode::closing) {
      return;
    }
    closing_after_write_ = true;
    if (!client_ || !client_->shutdown([this](int) { close_all(); })) {
      close_all();
    }
  }

  void relay(Why why) {
    f_.shard.counters().reality_relayed.fetch_add(1, std::memory_order_relaxed);
    f_.shard.log(Level::debug, Event::reality_relayed, {{Field::reason, static_cast<std::int64_t>(why)}});
    timer_.stop();
    mode_ = Mode::connecting;
    const auto now = std::chrono::steady_clock::now();
    if (f_.target && now - f_.resolved_at < target_cache) {
      connect_upstream(*f_.target);
      return;
    }
    struct Resolve {
      uv_getaddrinfo_t req{};
      RConn* conn = nullptr;
      std::weak_ptr<bool> alive;
    };
    auto* r = new Resolve;
    r->req.data = r;
    r->conn = this;
    r->alive = alive_;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const auto port = std::to_string(f_.cfg.target_port);
    if (uv_getaddrinfo(
            f_.shard.loop().native(), &r->req,
            [](uv_getaddrinfo_t* req, int status, addrinfo* res) {
              std::unique_ptr<Resolve> r(static_cast<Resolve*>(req->data));
              if (!r->alive.expired()) {
                r->conn->on_resolved(status, res);
              }
              uv_freeaddrinfo(res);
            },
            f_.cfg.target_host.c_str(), port.c_str(), &hints) != 0) {
      delete r;
      upstream_failed(UpstreamFailure::resolve_start);
    }
  }

  void on_resolved(int status, addrinfo* res) {
    if (mode_ == Mode::closing) {
      return;
    }
    if (status != 0 || res == nullptr) {
      upstream_failed(UpstreamFailure::resolve);
      return;
    }
    sockaddr_storage ss{};
    std::memcpy(&ss, res->ai_addr, std::min<std::size_t>(res->ai_addrlen, sizeof(ss)));
    f_.target = ss;
    f_.resolved_at = std::chrono::steady_clock::now();
    connect_upstream(ss);
  }

  void connect_upstream(const sockaddr_storage& to) {
    auto stream = core::TcpStream::connect(f_.shard.loop(), address_of(to), [this](int status) { on_connected(status); });
    if (!stream) {
      upstream_failed(UpstreamFailure::connect_start);
      return;
    }
    upstream_ = std::move(*stream);
  }

  void on_connected(int status) {
    if (mode_ == Mode::closing) {
      return;
    }
    if (status != 0) {
      f_.target.reset();
      upstream_failed(UpstreamFailure::connect);
      return;
    }
    mode_ = Mode::relay;
    write_to(upstream_, pending_);
    pending_.clear();
    pending_.shrink_to_fit();
    if (mode_ != Mode::relay) {
      return;
    }
    upstream_->read({.data = [this](std::span<const std::uint8_t> d) { on_upstream(d); },
                     .end = [this](int status) { on_eof(false, status == UV_EOF); }},
                    f_.rbuf);
    if (client_eof_) {
      (void)upstream_->shutdown();
    }
  }

  void upstream_failed(UpstreamFailure why) {
    f_.shard.log(Level::warn, Event::reality_upstream_failed, {{Field::code, static_cast<std::int64_t>(why)}});
    close_all();
  }

  RealityFront::Impl& f_;
  Mode mode_ = Mode::sniff;
  std::unique_ptr<core::TcpStream> client_;
  std::unique_ptr<core::TcpStream> upstream_;
  core::Timer timer_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::vector<std::uint8_t> pending_;
  bool client_eof_ = false;
  bool upstream_eof_ = false;
  bool client_paused_ = false;
  bool upstream_paused_ = false;
  bool closing_after_write_ = false;
  SSL* ssl_ = nullptr;
};

RealityFront::Impl::Impl(Shard& s, RealitySettings c)
    : shard(s), cfg(std::move(c)), replay(std::chrono::seconds(2 * cfg.max_time_diff_s + 10)), reaper(s.loop()) {}

RealityFront::Impl::~Impl() = default;

void RealityFront::Impl::on_accept() {
  auto c = std::make_unique<RConn>(*this);
  RConn* raw = c.get();
  if (raw->start(*listener)) {
    conns.emplace(raw, std::move(c));
  }
}

void RealityFront::Impl::retire(RConn* c) {
  auto it = conns.find(c);
  if (it == conns.end()) {
    return;
  }
  retired.push_back(std::move(it->second));
  conns.erase(it);
  if (!reaper.active()) {
    reaper.start(std::chrono::milliseconds(0), [this] { retired.clear(); });
  }
}

void RealityFront::Impl::close() {
  *alive = false;
  probe_timer.reset();
  listener.reset();
  std::vector<RConn*> open;
  open.reserve(conns.size());
  for (const auto& [c, owned] : conns) {
    open.push_back(c);
  }
  for (RConn* c : open) {
    c->close_all();
  }
}

namespace {

reality::CertKind cert_kind(CertificateKey k) {
  switch (k) {
    case CertificateKey::ec_p384: return reality::CertKind::ec_p384;
    case CertificateKey::rsa2048: return reality::CertKind::rsa2048;
    case CertificateKey::rsa3072: return reality::CertKind::rsa3072;
    case CertificateKey::rsa4096: return reality::CertKind::rsa4096;
    default: return reality::CertKind::ec_p256;
  }
}

struct ProbeJob {
  uv_work_t req{};
  RealityFront::Impl* impl = nullptr;
  std::shared_ptr<bool> alive;
  std::string host;
  std::uint16_t port = 443;
  std::string sni;
  reality::CertKind current = reality::CertKind::ec_p256;
  core::Result<TargetProfile> result = core::fail(core::Errc::io);
  std::shared_ptr<const reality::CertKey> key;
};

}

void RealityFront::Impl::probe() {
  if (probing) {
    return;
  }
  probing = true;
  auto* job = new ProbeJob;
  job->req.data = job;
  job->impl = this;
  job->alive = alive;
  job->host = cfg.target_host;
  job->port = cfg.target_port;
  job->sni = cfg.server_names.empty() ? cfg.target_host : cfg.server_names.front();
  job->current = cert->kind();
  const int rc = uv_queue_work(
      shard.loop().native(), &job->req,
      [](uv_work_t* r) {
        auto* j = static_cast<ProbeJob*>(r->data);
        j->result = probe_target(j->host, j->port, j->sni, std::chrono::seconds(5));
        if (j->result) {
          const auto want = cert_kind(j->result->key);
          if (want != j->current) {
            auto k = std::make_shared<reality::CertKey>(want);
            if (k->valid()) {
              j->key = std::move(k);
            }
          }
        }
      },
      [](uv_work_t* r, int) {
        std::unique_ptr<ProbeJob> j(static_cast<ProbeJob*>(r->data));
        if (!*j->alive) {
          return;
        }
        j->impl->probing = false;
        if (!j->result) {
          j->impl->shard.log(Level::warn, Event::reality_upstream_failed, {{Field::code, static_cast<std::int64_t>(UpstreamFailure::probe)}});
          return;
        }
        j->impl->mirror(*j->result, std::move(j->key));
      });
  if (rc != 0) {
    delete job;
    probing = false;
  }
}

void RealityFront::Impl::mirror(const TargetProfile& t, std::shared_ptr<const reality::CertKey> key) {
  if (key) {
    cert = std::move(key);
  }
  cert_target = t.chain_count > 0 ? t.chain_bytes + 5 * (t.chain_count - 1) : 0;
  alpn.clear();
  if (!t.alpn.empty() && t.alpn.size() < 256) {
    alpn.push_back(static_cast<std::uint8_t>(t.alpn.size()));
    alpn.insert(alpn.end(), t.alpn.begin(), t.alpn.end());
  }
  if (t.group == SSL_GROUP_X25519) {
    groups = {SSL_GROUP_X25519, SSL_GROUP_X25519_MLKEM768};
  } else if (t.group == SSL_GROUP_SECP256R1) {
    groups = {SSL_GROUP_SECP256R1, SSL_GROUP_X25519, SSL_GROUP_X25519_MLKEM768};
  } else {
    groups = {SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519};
  }
  shard.log(Level::info, Event::reality_mirrored,
            {{Field::code, std::int64_t{t.group}}, {Field::bytes, static_cast<std::int64_t>(cert_target)},
             {Field::count, static_cast<std::int64_t>(t.chain_count)}});
}

RealityFront::RealityFront(Shard& shard, RealitySettings settings)
    : impl_(std::make_unique<Impl>(shard, std::move(settings))) {}

RealityFront::~RealityFront() { impl_->close(); }

core::Status RealityFront::listen() {
  auto& f = *impl_;
  if (!f.cert->valid()) {
    return core::fail(core::Errc::tls);
  }
  f.ctx.reset(SSL_CTX_new(TLS_method()));
  if (!f.ctx) {
    return core::fail(core::Errc::tls);
  }
  SSL_CTX_set_min_proto_version(f.ctx.get(), TLS1_3_VERSION);
  SSL_CTX_set_max_proto_version(f.ctx.get(), TLS1_3_VERSION);
  const std::uint16_t groups[] = {SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519};
  SSL_CTX_set1_group_ids(f.ctx.get(), groups, 2);
  SSL_CTX_set_alpn_select_cb(
      f.ctx.get(),
      [](SSL*, const std::uint8_t** out, std::uint8_t* out_len, const std::uint8_t* in, unsigned in_len, void* arg) {
        auto* impl = static_cast<Impl*>(arg);
        if (impl->alpn.empty()) {
          return SSL_TLSEXT_ERR_NOACK;
        }
        std::uint8_t* sel = nullptr;
        if (SSL_select_next_proto(&sel, out_len, impl->alpn.data(), static_cast<unsigned>(impl->alpn.size()), in,
                                  in_len) != OPENSSL_NPN_NEGOTIATED) {
          return SSL_TLSEXT_ERR_NOACK;
        }
        *out = sel;
        return SSL_TLSEXT_ERR_OK;
      },
      &f);
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(f.cfg.listen.port);
  sa.sin_addr.s_addr = htonl(f.cfg.listen.addr.value);
  auto bound = core::TcpListener::bind(f.shard.loop(), core::Address::from(reinterpret_cast<const sockaddr*>(&sa),
                                                                          sizeof sa));
  if (!bound) {
    return core::fail(core::Errc::socket);
  }
  f.listener = std::move(*bound);
#ifdef TCP_CONGESTION
  if (!f.cfg.congestion.empty()) {
    const int fd = f.listener->fd();
    if (fd < 0 ||
        ::setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, f.cfg.congestion.data(),
                     static_cast<socklen_t>(f.cfg.congestion.size())) != 0) {
      f.shard.log(Level::warn, Event::congestion_unavailable, {});
    }
  }
#endif
#ifdef TCP_NOTSENT_LOWAT
  {
    // Accepted sockets inherit it: unsent bytes wait in the HTTP/2 session, where the tunnel goes first.
    const int fd = f.listener->fd();
    const int lowat = core::h2::socket_unsent;
    if (fd >= 0) {
      (void)::setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
    }
  }
#endif
  if (!f.listener->listen(512, [&f] { f.on_accept(); })) {
    f.listener.reset();
    return core::fail(core::Errc::socket);
  }
  f.probe_timer = std::make_unique<core::Timer>(f.shard.loop());
  f.probe_timer->start(std::chrono::milliseconds(0), std::chrono::minutes(10), [&f] { f.probe(); });
  return {};
}

void RealityFront::close() { impl_->close(); }


}
