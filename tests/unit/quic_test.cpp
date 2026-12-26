#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

#include <arpa/inet.h>
#include <netinet/in.h>

#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/obj.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "core/base/crypto.hpp"
#include "core/base/pin.hpp"
#include "core/io/stream_window.hpp"
#include "core/io/udp.hpp"
#include "core/quic/quic.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/wire/capsule.hpp"

using namespace roommate::core;
using namespace std::chrono_literals;

namespace {

struct CertFiles {
  std::filesystem::path dir;
  std::string cert;
  std::string key;
};

CertFiles make_cert(const std::string& host) {
  CertFiles out;
  out.dir = std::filesystem::temp_directory_path() / ("quic_test_" + std::to_string(crypto::random_u64()));
  std::filesystem::create_directories(out.dir);
  out.cert = (out.dir / "cert.pem").string();
  out.key = (out.dir / "key.pem").string();

  EVP_PKEY* pkey = EVP_PKEY_new();
  EC_KEY* ec = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
  EC_KEY_generate_key(ec);
  EVP_PKEY_assign_EC_KEY(pkey, ec);

  X509* x = X509_new();
  X509_set_version(x, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
  X509_gmtime_adj(X509_getm_notBefore(x), -3600);
  X509_gmtime_adj(X509_getm_notAfter(x), 3600);
  X509_set_pubkey(x, pkey);
  X509_NAME* name = X509_get_subject_name(x);
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(host.c_str()), -1, -1, 0);
  X509_set_issuer_name(x, name);
  const std::string san = "DNS:" + host;
  X509_EXTENSION* ext = X509V3_EXT_nconf_nid(nullptr, nullptr, NID_subject_alt_name, san.c_str());
  X509_add_ext(x, ext, -1);
  X509_EXTENSION_free(ext);
  X509_sign(x, pkey, EVP_sha256());

  FILE* f = std::fopen(out.cert.c_str(), "w");
  PEM_write_X509(f, x);
  std::fclose(f);
  f = std::fopen(out.key.c_str(), "w");
  PEM_write_PrivateKey(f, pkey, nullptr, nullptr, 0, nullptr, nullptr);
  std::fclose(f);
  X509_free(x);
  EVP_PKEY_free(pkey);
  return out;
}

Address loopback(std::uint16_t port) { return Address::from(Endpoint{Ipv4{0x7f000001}, port}); }

std::vector<std::uint8_t> fake_packet(std::size_t size, std::uint32_t seq) {
  std::vector<std::uint8_t> p(size, 0);
  p[0] = 0x45;
  p[2] = static_cast<std::uint8_t>(size >> 8);
  p[3] = static_cast<std::uint8_t>(size & 0xff);
  p[9] = 17;
  std::memcpy(p.data() + 20, &seq, sizeof(seq));
  return p;
}

struct Server {
  Loop& loop;
  std::shared_ptr<quic::TlsContext> tls;
  std::unique_ptr<UdpSocket> sock;
  std::map<std::string, quic::Conn*> by_cid;
  std::vector<std::unique_ptr<quic::Conn>> conns;
  std::array<std::uint8_t, 32> secret = crypto::random_array<32>();
  std::function<bool(const quic::QuicRequest&)> accept = [](const quic::QuicRequest&) { return true; };
  std::function<void(quic::Conn&)> on_open;
  std::function<void(std::span<const std::uint8_t>)> on_datagram;
  std::function<void(capsule::View)> on_capsule;
  bool require_token = false;
  int closed = 0;
  StreamHandlers streams;

  explicit Server(Loop& l) : loop(l) {}

  void start(const CertFiles& c) {
    tls = *quic::TlsContext::server(c.cert, c.key);
    sock = *UdpSocket::bind(loop, loopback(0), [this](auto pkt, const auto& from) { on_recv(pkt, from); });
  }

  std::uint16_t port() const { return ntohs(reinterpret_cast<const sockaddr_in*>(sock->local().get())->sin_port); }

  void on_recv(std::span<const std::uint8_t> pkt, const Address& from) {
    auto dcid = quic::packet_dcid(pkt);
    if (!dcid) {
      return;
    }
    if (auto it = by_cid.find(*dcid); it != by_cid.end()) {
      it->second->on_packet(pkt, from);
      return;
    }
    auto init = quic::parse_initial(pkt);
    if (!init || (require_token && init->token.empty())) {
      return;
    }
    quic::ConnCallbacks cb;
    cb.send = [this](auto data, const auto& to) { sock->send(data, to); };
    cb.on_request = [this](const quic::QuicRequest& r) { return accept(r); };
    cb.on_datagram = [this](auto d) {
      if (on_datagram) {
        on_datagram(d);
      }
    };
    cb.on_capsule = [this](capsule::View v) {
      if (on_capsule) {
        on_capsule(v);
      }
    };
    auto slot = std::make_shared<quic::Conn*>(nullptr);
    cb.on_cid_new = [this, slot](const std::string& k) { by_cid[k] = *slot; };
    cb.on_cid_retired = [this](const std::string& k) { by_cid.erase(k); };
    cb.on_closed = [this, slot](Errc) {
      ++closed;
      std::erase_if(by_cid, [slot](const auto& kv) { return kv.second == *slot; });
    };
    quic::Conn::ServerConfig cfg;
    cfg.local = sock->local();
    cfg.remote = from;
    cfg.initial_packet = pkt;
    cfg.static_secret = secret;
    auto c = quic::Conn::server(loop, tls, cfg, std::move(cb));
    if (!c) {
      return;
    }
    *slot = c->get();
    (*c)->set_handlers(streams);
    for (const auto& k : (*c)->cids()) {
      by_cid[k] = c->get();
    }
    if (on_open) {
      on_open(**c);
    }
    conns.push_back(std::move(*c));
  }
};

struct Client {
  Loop& loop;
  std::unique_ptr<UdpSocket> sock;
  std::unique_ptr<quic::Conn> conn;
  int status = 0;
  bool closed = false;
  std::vector<std::vector<std::uint8_t>> capsules;
  std::function<void(std::span<const std::uint8_t>)> on_datagram;
  std::function<void(capsule::View)> on_capsule;
  StreamHandlers streams;

  explicit Client(Loop& l) : loop(l) {}

  Status start(std::uint16_t port, const std::string& ca, const std::string& sni, std::vector<std::uint8_t> token,
               std::string session = "x", const std::string& pin = {}) {
    auto tls = quic::TlsContext::client(ca, pin);
    if (!tls) {
      return fail(tls.error());
    }
    auto s = UdpSocket::connect(loop, loopback(port), [this](auto pkt, const auto& from) {
      if (conn) {
        conn->on_packet(pkt, from);
      }
    });
    if (!s) {
      return fail(s.error());
    }
    sock = std::move(*s);
    quic::ConnCallbacks cb;
    cb.send = [this](auto data, const auto& to) { sock->send(data, to); };
    cb.on_response = [this](int st) { status = st; };
    cb.on_capsule = [this](capsule::View v) {
      if (on_capsule) {
        on_capsule(v);
      } else {
        capsules.emplace_back(v.value.begin(), v.value.end());
      }
    };
    cb.on_datagram = [this](auto d) {
      if (on_datagram) {
        on_datagram(d);
      }
    };
    cb.on_closed = [this](Errc) { closed = true; };
    quic::Conn::ClientConfig cfg;
    cfg.sni = sni;
    cfg.token = std::move(token);
    cfg.local = sock->local();
    cfg.remote = loopback(port);
    auto c = quic::Conn::client(loop, *tls, cfg, std::move(cb));
    if (!c) {
      return fail(c.error());
    }
    conn = std::move(*c);
    conn->set_handlers(streams);
    quic::QuicRequest r;
    r.protocol = std::string(quic::connect_ip_protocol);
    r.authority = sni;
    r.path = std::string(quic::connect_ip_path);
    r.session = std::move(session);
    return conn->submit_connect_ip(std::move(r));
  }
};

template <typename Pred>
bool run_until(Loop& loop, Pred pred, std::chrono::milliseconds limit = 5000ms) {
  const auto end = loop.now() + limit;
  Timer guard(loop);
  guard.start(10ms, 10ms, [] {});
  while (!pred()) {
    if (loop.now() > end) {
      return false;
    }
    loop.run_once();
  }
  return true;
}

class QuicTest : public ::testing::Test {
protected:
  void SetUp() override {
    loop = *Loop::create();
    cert = make_cert("vpn.test");
  }
  void TearDown() override { std::filesystem::remove_all(cert.dir); }

  std::unique_ptr<Loop> loop;
  CertFiles cert;
};

}

TEST_F(QuicTest, LargeCapsuleStreamBothWays) {
  Server srv(*loop);
  srv.start(cert);
  std::size_t srv_bytes = 0;
  std::size_t srv_caps = 0;
  srv.on_capsule = [&](capsule::View v) {
    ++srv_caps;
    srv_bytes += v.value.size();
  };
  Client cl(*loop);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200; }));
  std::vector<std::uint8_t> big;
  std::vector<std::uint8_t> payload(60000, 0xab);
  for (int i = 0; i < 64; ++i) {
    capsule::append_header(big, 0x2b7e5ad1, payload.size());
    big.insert(big.end(), payload.begin(), payload.end());
  }
  cl.conn->send_capsules(std::span(big).first(100));
  cl.conn->send_capsules(std::span(big).subspan(100));
  ASSERT_TRUE(run_until(*loop, [&] { return srv_caps == 64; }, 10000ms));
  EXPECT_EQ(srv_bytes, 64u * 60000u);
}

// A client keeps a message in memory until all of it has come.
TEST_F(QuicTest, EndlessMessageClosesTheConnection) {
  std::vector<std::uint8_t> header;
  capsule::append_header(header, 0x2b7e5ad1, capsule::max_capsule_value + 1);
  Server srv(*loop);
  srv.start(cert);
  Client cl(*loop);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200; }));
  cl.conn->send_capsules(header);
  EXPECT_TRUE(run_until(*loop, [&] { return cl.closed; })) << "a server takes only short ones";
  header.clear();
  capsule::append_header(header, 0x2b7e5ad1, capsule::max_from_server + 1);
  Client other(*loop);
  ASSERT_TRUE(other.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return other.status == 200; }));
  srv.conns.back()->send_capsules(header);
  EXPECT_TRUE(run_until(*loop, [&] { return other.closed; }));
}

TEST_F(QuicTest, RejectedRequestClosesClient) {
  Server srv(*loop);
  srv.start(cert);
  srv.accept = [](const quic::QuicRequest&) { return false; };
  Client cl(*loop);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.closed; }));
  EXPECT_NE(cl.status, 200);
  EXPECT_FALSE(cl.conn->send_datagram(fake_packet(100, 0)));
}

TEST_F(QuicTest, WrongNameFailsHandshake) {
  Server srv(*loop);
  srv.start(cert);
  bool asked = false;
  srv.accept = [&](const quic::QuicRequest&) { return asked = true; };
  Client cl(*loop);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "other.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.closed; }));
  EXPECT_FALSE(asked);
  EXPECT_NE(cl.status, 200);
}

TEST_F(QuicTest, UntrustedCertFailsHandshake) {
  Server srv(*loop);
  srv.start(cert);
  auto other = make_cert("vpn.test");
  Client cl(*loop);
  ASSERT_TRUE(cl.start(srv.port(), other.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.closed; }));
  EXPECT_NE(cl.status, 200);
  std::filesystem::remove_all(other.dir);
}

TEST_F(QuicTest, AFingerprintAcceptsOnlyThatCertificateWhateverItsName) {
  std::ifstream in(cert.cert);
  const std::string pem((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  bssl::UniquePtr<BIO> bio(BIO_new_mem_buf(pem.data(), static_cast<ossl_ssize_t>(pem.size())));
  bssl::UniquePtr<X509> x(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
  ASSERT_TRUE(x);
  const auto pin = certificate_pin(x.get());
  ASSERT_TRUE(valid_pin(pin));
  auto wrong = pin;
  wrong[0] = wrong[0] == 'A' ? 'B' : 'A';
  for (const auto& [use, works] : {std::pair{pin, true}, std::pair{wrong, false}}) {
    Server srv(*loop);
    srv.start(cert);
    Client cl(*loop);
    ASSERT_TRUE(cl.start(srv.port(), "", "203.0.113.5", {1}, "x", use));
    run_until(*loop, [&] { return cl.status != 0 || cl.closed; }, 5000ms);
    EXPECT_EQ(cl.status == 200, works);
  }
}

TEST_F(QuicTest, NoTokenGetsNoResponse) {
  Server srv(*loop);
  srv.require_token = true;
  srv.start(cert);
  std::size_t received = 0;
  auto s = UdpSocket::connect(*loop, loopback(srv.port()), [&](auto, const auto&) { ++received; });
  ASSERT_TRUE(s);
  quic::ConnCallbacks cb;
  auto* sock = s->get();
  cb.send = [sock](auto d, const auto& to) { sock->send(d, to); };
  quic::Conn::ClientConfig cfg;
  cfg.sni = "vpn.test";
  cfg.local = (*s)->local();
  cfg.remote = loopback(srv.port());
  auto c = quic::Conn::client(*loop, *quic::TlsContext::client(cert.cert), cfg, std::move(cb));
  ASSERT_TRUE(c);
  run_until(*loop, [] { return false; }, 1500ms);
  EXPECT_EQ(received, 0u);
  EXPECT_TRUE(srv.conns.empty());
}

namespace {

// A server that accepts every TCP stream and echoes it, closing its side after the client's FIN.
struct EchoStreams {
  Server& srv;
  std::vector<std::string> authorities;
  std::map<std::int64_t, bool> closed;
  bool consume = true;
  std::size_t received = 0;

  explicit EchoStreams(Server& s) : srv(s) {
    srv.streams.on_connect = [this](std::int64_t id, std::string_view a) {
      authorities.emplace_back(a);
      if (a.starts_with("10.")) {
        srv.conns.front()->refuse(id, 403);
      } else {
        srv.conns.front()->accept(id);
      }
    };
    srv.streams.on_data = [this](std::int64_t id, std::span<const std::uint8_t> d) {
      received += d.size();
      if (consume) {
        srv.conns.front()->write(id, d);
        srv.conns.front()->consumed(id, d.size());
      }
    };
    srv.streams.on_fin = [this](std::int64_t id) { srv.conns.front()->finish(id); };
    srv.streams.on_closed = [this](std::int64_t id) { closed[id] = true; };
  }
};

struct StreamSide {
  std::map<std::int64_t, int> status;
  std::map<std::int64_t, std::vector<std::uint8_t>> got;
  std::map<std::int64_t, bool> fin;
  std::map<std::int64_t, bool> closed;
  std::map<std::int64_t, int> writable;

  void attach(Client& cl) {
    cl.streams.on_response = [this](std::int64_t id, int st) { status[id] = st; };
    cl.streams.on_data = [this, &cl](std::int64_t id, std::span<const std::uint8_t> d) {
      got[id].insert(got[id].end(), d.begin(), d.end());
      cl.conn->consumed(id, d.size());
    };
    cl.streams.on_fin = [this](std::int64_t id) { fin[id] = true; };
    cl.streams.on_closed = [this](std::int64_t id) { closed[id] = true; };
    cl.streams.on_writable = [this](std::int64_t id) { ++writable[id]; };
  }
};

std::vector<std::uint8_t> pattern(std::size_t n, std::uint8_t seed) {
  std::vector<std::uint8_t> v(n);
  for (std::size_t i = 0; i < n; ++i) {
    v[i] = static_cast<std::uint8_t>(seed + i * 7 + (i >> 9));
  }
  return v;
}

}

TEST_F(QuicTest, StreamRefusedGetsStatusAndCloses) {
  Server srv(*loop);
  srv.start(cert);
  EchoStreams echo(srv);
  Client cl(*loop);
  StreamSide side;
  side.attach(cl);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200; }));
  auto id = cl.conn->open("10.1.2.3:80");
  ASSERT_TRUE(id);
  ASSERT_TRUE(run_until(*loop, [&] { return side.closed[*id]; }));
  EXPECT_EQ(side.status[*id], 403);
  EXPECT_FALSE(cl.conn->write(*id, pattern(10, 1)));
  EXPECT_TRUE(cl.conn->tunnel_open());
  ASSERT_TRUE(run_until(*loop, [&] { return srv.conns.front()->streams() == 0; }));
}

TEST_F(QuicTest, SlowReceiverPausesSenderUntilConsumed) {
  Server srv(*loop);
  srv.start(cert);
  EchoStreams echo(srv);
  echo.consume = false;
  Client cl(*loop);
  StreamSide side;
  side.attach(cl);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200; }));
  auto id = cl.conn->open("203.0.113.10:80");
  ASSERT_TRUE(id);
  ASSERT_TRUE(run_until(*loop, [&] { return side.status[*id] == 200; }));
  const auto chunk = pattern(65536, 9);
  // Write whenever the stream says it may; the server takes no bytes, so once its first window is
  // full nothing more is acknowledged and the client stays paused.
  int rounds = 0;
  int seen = -1;
  while (side.writable[*id] != seen && rounds < 50) {
    seen = side.writable[*id];
    while (cl.conn->write(*id, chunk)) {
    }
    run_until(*loop, [] { return false; }, 300ms);
    ++rounds;
  }
  ASSERT_LT(rounds, 50);
  EXPECT_LE(echo.received, ReceiveLimits{}.first);
  EXPECT_GE(echo.received, ReceiveLimits{}.first / 2);
  srv.streams.on_data = nullptr;
  srv.conns.front()->consumed(*id, echo.received);
  ASSERT_TRUE(run_until(*loop, [&] { return side.writable[*id] > 0; }));
}
