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

#include "core/wire/capsule.hpp"
#include "core/base/crypto.hpp"
#include "core/base/pin.hpp"
#include "core/quic/quic.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/io/udp.hpp"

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
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(host.c_str()), -1, -1,
                             0);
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

Address loopback(std::uint16_t port) {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(port);
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
}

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
  quic::ConnCallbacks streams;

  explicit Server(Loop& l) : loop(l) {}

  void start(const CertFiles& c) {
    tls = *quic::TlsContext::server(c.cert, c.key);
    sock = *UdpSocket::bind(loop, loopback(0), [this](auto pkt, const auto& from) { on_recv(pkt, from); });
  }

  std::uint16_t port() const {
    return ntohs(reinterpret_cast<const sockaddr_in*>(sock->local().get())->sin_port);
  }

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
    cb.on_connect = streams.on_connect;
    cb.on_stream_data = streams.on_stream_data;
    cb.on_stream_fin = streams.on_stream_fin;
    cb.on_stream_closed = streams.on_stream_closed;
    cb.on_stream_writable = streams.on_stream_writable;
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
  quic::ConnCallbacks streams;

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
    cb.on_connect_response = streams.on_connect_response;
    cb.on_stream_data = streams.on_stream_data;
    cb.on_stream_fin = streams.on_stream_fin;
    cb.on_stream_closed = streams.on_stream_closed;
    cb.on_stream_writable = streams.on_stream_writable;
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

TEST_F(QuicTest, ConnectIpAcceptedCarriesCapsulesAndDatagrams) {
  Server srv(*loop);
  srv.start(cert);
  quic::QuicRequest seen;
  srv.accept = [&](const quic::QuicRequest& r) {
    seen = r;
    return true;
  };
  srv.on_open = [](quic::Conn& c) {
    std::vector<std::uint8_t> caps;
    std::array<capsule::AssignedAddress, 1> a{capsule::AssignedAddress{0, {4, {10, 66, 0, 2}}, 32}};
    capsule::append_address_assign(caps, a);
    c.send_capsules(caps);
  };
  std::vector<std::uint32_t> got_srv;
  srv.on_datagram = [&](auto d) {
    ASSERT_GE(d.size(), 25u);
    EXPECT_EQ(d[0], 0);
    std::uint32_t seq = 0;
    std::memcpy(&seq, d.data() + 1 + 20, sizeof(seq));
    got_srv.push_back(seq);
    srv.conns.front()->send_datagram(d.subspan(1));
  };

  Client cl(*loop);
  std::vector<std::uint32_t> got_cl;
  cl.on_datagram = [&](auto d) {
    std::uint32_t seq = 0;
    std::memcpy(&seq, d.data() + 1 + 20, sizeof(seq));
    got_cl.push_back(seq);
  };
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1, 2, 3}, "proof"));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200 && !cl.capsules.empty(); }));
  EXPECT_EQ(seen.method, "CONNECT");
  EXPECT_EQ(seen.protocol, "connect-ip");
  EXPECT_EQ(seen.path, quic::connect_ip_path);
  EXPECT_EQ(seen.authority, "vpn.test");
  EXPECT_EQ(seen.session, "proof");
  auto a = capsule::decode_address_assign(cl.capsules.front());
  ASSERT_TRUE(a);
  ASSERT_EQ(a->size(), 1u);
  EXPECT_EQ((*a)[0].addr.bytes[3], 2);
  EXPECT_TRUE(cl.conn->tunnel_open());

  constexpr std::uint32_t count = 2000;
  std::uint32_t sent = 0;
  Timer pump(*loop);
  pump.start(1ms, 1ms, [&] {
    for (int i = 0; i < 20 && sent < count; ++i, ++sent) {
      cl.conn->send_datagram(fake_packet(1280, sent));
    }
  });
  run_until(*loop, [&] { return got_cl.size() >= count; }, 10000ms);
  pump.stop();
  EXPECT_GE(got_srv.size(), count * 95 / 100);
  EXPECT_GE(got_cl.size(), count * 95 / 100);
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

TEST_F(QuicTest, TunnelOverQuicPipe) {
  Server srv(*loop);
  srv.start(cert);
  std::unique_ptr<quic::QuicPipe> srv_pipe;
  std::vector<std::vector<std::uint8_t>> srv_packets;
  Tunnel srv_tunnel(TunnelCallbacks{[&](auto p) { srv_packets.emplace_back(p.begin(), p.end()); }, nullptr, nullptr},
                    make_shaping_off());
  srv.on_open = [&](quic::Conn& c) {
    srv_pipe = std::make_unique<quic::QuicPipe>(c);
    srv_tunnel.set_pipe(srv_pipe.get());
    std::array<capsule::AssignedAddress, 1> a{capsule::AssignedAddress{0, {4, {10, 66, 0, 2}}, 32}};
    srv_tunnel.send_address_assign(a);
    std::array<capsule::IpRange, 1> r{capsule::IpRange{{4, {0, 0, 0, 0}}, {4, {255, 255, 255, 255}}, 0}};
    srv_tunnel.send_routes(r);
  };
  srv.on_capsule = [&](capsule::View v) { (void)srv_tunnel.on_capsule(v); };
  srv.on_datagram = [&](auto d) { (void)srv_tunnel.on_datagram(d); };

  Client cl(*loop);
  std::vector<capsule::AssignedAddress> addrs;
  std::vector<capsule::IpRange> routes;
  std::vector<std::vector<std::uint8_t>> cl_packets;
  Tunnel cl_tunnel(TunnelCallbacks{[&](auto p) { cl_packets.emplace_back(p.begin(), p.end()); },
                                   [&](auto a) { addrs = std::move(a); }, [&](auto r) { routes = std::move(r); }},
                   make_shaping_off());
  cl.on_capsule = [&](capsule::View v) { (void)cl_tunnel.on_capsule(v); };
  cl.on_datagram = [&](auto d) { (void)cl_tunnel.on_datagram(d); };
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return !addrs.empty() && !routes.empty(); }));
  quic::QuicPipe cl_pipe(*cl.conn);
  cl_tunnel.set_pipe(&cl_pipe);

  auto p1 = fake_packet(1280, 7);
  auto p2 = fake_packet(60, 8);
  EXPECT_TRUE(cl_tunnel.send_packet(p1));
  EXPECT_TRUE(srv_tunnel.send_packet(p2));
  ASSERT_TRUE(run_until(*loop, [&] { return !srv_packets.empty() && !cl_packets.empty(); }));
  EXPECT_EQ(srv_packets.front(), p1);
  EXPECT_EQ(cl_packets.front(), p2);
  EXPECT_EQ(routes.size(), 1u);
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
    srv.streams.on_stream_data = [this](std::int64_t id, std::span<const std::uint8_t> d) {
      received += d.size();
      if (consume) {
        srv.conns.front()->stream_write(id, d);
        srv.conns.front()->stream_consumed(id, d.size());
      }
    };
    srv.streams.on_stream_fin = [this](std::int64_t id) { srv.conns.front()->stream_finish(id); };
    srv.streams.on_stream_closed = [this](std::int64_t id) { closed[id] = true; };
  }
};

struct StreamSide {
  std::map<std::int64_t, int> status;
  std::map<std::int64_t, std::vector<std::uint8_t>> got;
  std::map<std::int64_t, bool> fin;
  std::map<std::int64_t, bool> closed;
  std::map<std::int64_t, int> writable;

  void attach(Client& cl) {
    cl.streams.on_connect_response = [this](std::int64_t id, int st) { status[id] = st; };
    cl.streams.on_stream_data = [this, &cl](std::int64_t id, std::span<const std::uint8_t> d) {
      got[id].insert(got[id].end(), d.begin(), d.end());
      cl.conn->stream_consumed(id, d.size());
    };
    cl.streams.on_stream_fin = [this](std::int64_t id) { fin[id] = true; };
    cl.streams.on_stream_closed = [this](std::int64_t id) { closed[id] = true; };
    cl.streams.on_stream_writable = [this](std::int64_t id) { ++writable[id]; };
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

TEST_F(QuicTest, StreamEchoesBothWaysAndHalfCloses) {
  Server srv(*loop);
  srv.start(cert);
  EchoStreams echo(srv);
  Client cl(*loop);
  StreamSide side;
  side.attach(cl);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200; }));
  auto id = cl.conn->open_stream("203.0.113.10:80");
  ASSERT_TRUE(id);
  const auto data = pattern(3 * 1024 * 1024, 3);
  for (std::size_t off = 0; off < data.size(); off += 16384) {
    cl.conn->stream_write(*id, std::span(data).subspan(off, std::min<std::size_t>(16384, data.size() - off)));
  }
  cl.conn->stream_finish(*id);
  ASSERT_TRUE(run_until(*loop, [&] { return side.closed[*id] && echo.closed[*id]; }, 15000ms));
  EXPECT_EQ(side.status[*id], 200);
  EXPECT_TRUE(side.fin[*id]);
  EXPECT_EQ(side.got[*id], data);
  ASSERT_EQ(echo.authorities.size(), 1u);
  EXPECT_EQ(echo.authorities[0], "203.0.113.10:80");
  EXPECT_EQ(cl.conn->streams(), 0u);
  EXPECT_EQ(srv.conns.front()->streams(), 0u);
  EXPECT_TRUE(cl.conn->tunnel_open());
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
  auto id = cl.conn->open_stream("10.1.2.3:80");
  ASSERT_TRUE(id);
  ASSERT_TRUE(run_until(*loop, [&] { return side.closed[*id]; }));
  EXPECT_EQ(side.status[*id], 403);
  EXPECT_FALSE(cl.conn->stream_write(*id, pattern(10, 1)));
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
  auto id = cl.conn->open_stream("203.0.113.10:80");
  ASSERT_TRUE(id);
  ASSERT_TRUE(run_until(*loop, [&] { return side.status[*id] == 200; }));
  const auto chunk = pattern(65536, 9);
  // Write whenever the stream says it may; the server takes no bytes, so once its 1 MiB window is
  // full nothing more is acknowledged and the client stays paused.
  int rounds = 0;
  int seen = -1;
  while (side.writable[*id] != seen && rounds < 50) {
    seen = side.writable[*id];
    while (cl.conn->stream_write(*id, chunk)) {
    }
    run_until(*loop, [] { return false; }, 300ms);
    ++rounds;
  }
  ASSERT_LT(rounds, 50);
  EXPECT_LE(echo.received, std::size_t{1} << 20);
  EXPECT_GE(echo.received, std::size_t{1} << 19);
  srv.streams.on_stream_data = nullptr;
  srv.conns.front()->stream_consumed(*id, echo.received);
  ASSERT_TRUE(run_until(*loop, [&] { return side.writable[*id] > 0; }));
}

TEST_F(QuicTest, FiftyStreamsBesideTheTunnel) {
  Server srv(*loop);
  srv.start(cert);
  EchoStreams echo(srv);
  std::size_t dgrams = 0;
  srv.on_datagram = [&](auto) { ++dgrams; };
  Client cl(*loop);
  StreamSide side;
  side.attach(cl);
  ASSERT_TRUE(cl.start(srv.port(), cert.cert, "vpn.test", {1}));
  ASSERT_TRUE(run_until(*loop, [&] { return cl.status == 200; }));
  std::vector<std::int64_t> ids;
  for (int i = 0; i < 50; ++i) {
    auto id = cl.conn->open_stream("203.0.113.10:" + std::to_string(1000 + i));
    ASSERT_TRUE(id);
    ids.push_back(*id);
    cl.conn->stream_write(*id, pattern(65536, static_cast<std::uint8_t>(i)));
    cl.conn->stream_finish(*id);
  }
  for (std::uint32_t i = 0; i < 100; ++i) {
    cl.conn->send_datagram(fake_packet(1000, i));
  }
  ASSERT_TRUE(run_until(*loop, [&] {
    return std::ranges::all_of(ids, [&](auto id) { return side.closed[id]; });
  }, 15000ms));
  for (int i = 0; i < 50; ++i) {
    EXPECT_EQ(side.got[ids[static_cast<std::size_t>(i)]], pattern(65536, static_cast<std::uint8_t>(i)));
  }
  EXPECT_GE(dgrams, 90u);
  EXPECT_TRUE(cl.conn->tunnel_open());
}
