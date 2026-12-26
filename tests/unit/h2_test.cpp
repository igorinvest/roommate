#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "core/base/varint.hpp"
#include "core/h2/h2.hpp"

using roommate::core::StreamHandlers;
using roommate::core::StreamId;
namespace h2 = roommate::core::h2;
namespace varint = roommate::core::varint;

namespace {

h2::Http2Request connect_ip() {
  return {"CONNECT", std::string(h2::connect_ip_protocol), "https", "example.com", std::string(h2::connect_ip_path)};
}

struct Pair {
  std::vector<std::uint8_t> to_server, to_client;
  std::unique_ptr<h2::Http2Session> client, server;
  std::vector<std::uint8_t> client_got, server_got;
  std::vector<h2::Http2Request> requests;
  int status = 0;
  int client_ends = 0;
  int server_ends = 0;
  bool accept = true;

  void make() {
    h2::Http2Callbacks sc;
    sc.send = [this](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
    sc.on_request = [this](const h2::Http2Request& r) {
      requests.push_back(r);
      return accept;
    };
    sc.on_body = [this](std::span<const std::uint8_t> b) { server_got.insert(server_got.end(), b.begin(), b.end()); };
    sc.on_end = [this] { ++server_ends; };
    server = std::move(*h2::Http2Session::server(std::move(sc)));

    h2::Http2Callbacks cc;
    cc.send = [this](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
    cc.on_response = [this](int s) { status = s; };
    cc.on_body = [this](std::span<const std::uint8_t> b) { client_got.insert(client_got.end(), b.begin(), b.end()); };
    cc.on_end = [this] { ++client_ends; };
    client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip()));
  }

  // Moves bytes both ways in pieces of at most `chunk`, like TLS reads would.
  void pump(std::size_t chunk = 1u << 20) {
    for (int i = 0; i < 10000 && (!to_server.empty() || !to_client.empty()); ++i) {
      if (!to_server.empty() && server) {
        const auto n = std::min(chunk, to_server.size());
        std::vector<std::uint8_t> b(to_server.begin(), to_server.begin() + static_cast<std::ptrdiff_t>(n));
        to_server.erase(to_server.begin(), to_server.begin() + static_cast<std::ptrdiff_t>(n));
        ASSERT_TRUE(server->feed(b));
      }
      if (!to_client.empty() && client) {
        const auto n = std::min(chunk, to_client.size());
        std::vector<std::uint8_t> b(to_client.begin(), to_client.begin() + static_cast<std::ptrdiff_t>(n));
        to_client.erase(to_client.begin(), to_client.begin() + static_cast<std::ptrdiff_t>(n));
        ASSERT_TRUE(client->feed(b));
      }
    }
  }
};

std::vector<std::uint8_t> pattern(std::size_t n, std::uint8_t seed) {
  std::vector<std::uint8_t> v(n);
  for (std::size_t i = 0; i < n; ++i) {
    v[i] = static_cast<std::uint8_t>(i * 31 + seed);
  }
  return v;
}

}

TEST(H2, QueueLimitRefusesSend) {
  Pair p;
  p.make();
  p.pump();
  const auto chunk = pattern(1u << 20, 5);
  int accepted = 0;
  while (p.server->send(chunk) && accepted < 100) {
    ++accepted;
  }
  // 16 MiB go out under the window, then 4 MiB queue before send says no.
  EXPECT_LT(accepted, 100);
  EXPECT_GT(p.server->queued(), 0u);
}

TEST(H2, RejectedRequestEndsClient) {
  Pair p;
  p.accept = false;
  p.make();
  ASSERT_TRUE(p.client->send(pattern(10, 6)));
  p.pump();
  EXPECT_EQ(p.requests.size(), 1u);
  EXPECT_TRUE(p.server_got.empty());
  EXPECT_EQ(p.client_ends, 1);
  EXPECT_TRUE(p.client->ended());
  EXPECT_FALSE(p.client->send(pattern(10, 7)));
}

TEST(H2, ServerRefusesWrongProtocolWithoutAsking) {
  std::vector<std::uint8_t> to_server, to_client;
  int asked = 0, ends = 0;
  h2::Http2Callbacks sc;
  sc.send = [&](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
  sc.on_request = [&](const h2::Http2Request&) { return ++asked > 0; };
  auto server = std::move(*h2::Http2Session::server(std::move(sc)));
  h2::Http2Callbacks cc;
  cc.send = [&](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
  cc.on_end = [&] { ++ends; };
  auto req = connect_ip();
  req.protocol = "websocket";
  auto client = std::move(*h2::Http2Session::client(std::move(cc), req));
  for (int i = 0; i < 5; ++i) {
    auto a = std::move(to_server);
    to_server.clear();
    ASSERT_TRUE(server->feed(a));
    auto b = std::move(to_client);
    to_client.clear();
    if (client->ended()) {
      break;
    }
    ASSERT_TRUE(client->feed(b));
  }
  EXPECT_EQ(asked, 0);
  EXPECT_EQ(ends, 1);
}

TEST(H2, GarbageFailsServer) {
  h2::Http2Callbacks sc;
  std::vector<std::uint8_t> out;
  sc.send = [&](std::span<const std::uint8_t> b) { out.insert(out.end(), b.begin(), b.end()); };
  auto server = std::move(*h2::Http2Session::server(std::move(sc)));
  const std::string junk = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
  EXPECT_FALSE(server->feed(std::span(reinterpret_cast<const std::uint8_t*>(junk.data()), junk.size())));
  EXPECT_TRUE(server->ended());
  EXPECT_FALSE(server->feed(std::span(reinterpret_cast<const std::uint8_t*>(junk.data()), junk.size())));
}

TEST(H2, OwnerMayDestroySessionInsideCallbacks) {
  Pair p;
  p.make();
  p.pump();
  h2::Http2Callbacks cc;
  std::unique_ptr<h2::Http2Session> client;
  std::vector<std::uint8_t> to_server;
  cc.send = [&](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
  cc.on_body = [&](std::span<const std::uint8_t>) { client.reset(); };
  client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip()));
  // Feed a fresh server the new client's bytes, then hand the reply plus body back.
  h2::Http2Callbacks sc;
  std::vector<std::uint8_t> to_client;
  sc.send = [&](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
  sc.on_request = [](const h2::Http2Request&) { return true; };
  auto server = std::move(*h2::Http2Session::server(std::move(sc)));
  ASSERT_TRUE(server->feed(to_server));
  ASSERT_TRUE(server->send(pattern(1000, 8)));
  ASSERT_TRUE(client->feed(to_client));
  EXPECT_EQ(client, nullptr);
}

namespace {

// A client and server pair with TCP-stream callbacks recorded per stream id.
struct Streams {
  std::vector<std::uint8_t> to_server, to_client;
  std::unique_ptr<h2::Http2Session> client, server;
  std::map<StreamId, std::string> connects;
  std::map<StreamId, int> responses;
  std::map<StreamId, std::vector<std::uint8_t>> server_data, client_data;
  std::set<StreamId> server_fin, client_fin, server_closed, client_closed, client_writable;
  bool auto_accept = true;
  bool server_consumes = true;
  std::vector<std::uint8_t> server_body;
  // How much the client's carrier holds before it is full (Callbacks::send_room).
  std::size_t client_room = SIZE_MAX;
  // The carrier's socket takes everything at once: its room never shrinks.
  bool instant_carrier = false;

  void make(h2::Http2Settings settings = {}) {
    h2::Http2Callbacks sc;
    sc.send = [this](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
    sc.on_request = [](const h2::Http2Request&) { return true; };
    sc.on_body = [this](std::span<const std::uint8_t> b) { server_body.insert(server_body.end(), b.begin(), b.end()); };
    StreamHandlers on_server;
    on_server.on_connect = [this](StreamId id, std::string_view a) {
      connects[id] = std::string(a);
      if (auto_accept) {
        server->accept(id);
      }
    };
    on_server.on_data = [this](StreamId id, std::span<const std::uint8_t> b) {
      server_data[id].insert(server_data[id].end(), b.begin(), b.end());
      if (server_consumes) {
        server->consumed(id, b.size());
      }
    };
    on_server.on_fin = [this](StreamId id) { server_fin.insert(id); };
    on_server.on_closed = [this](StreamId id) { server_closed.insert(id); };
    server = std::move(*h2::Http2Session::server(std::move(sc), settings));
    server->set_handlers(std::move(on_server));

    h2::Http2Callbacks cc;
    cc.send = [this](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
    // A carrier that holds what it was given until pump() delivers it.
    cc.send_room = [this]() -> std::size_t {
      if (client_room == SIZE_MAX || instant_carrier) {
        return client_room;
      }
      return to_server.size() < client_room ? client_room - to_server.size() : 0;
    };
    StreamHandlers on_client;
    on_client.on_response = [this](StreamId id, int s) { responses[id] = s; };
    on_client.on_data = [this](StreamId id, std::span<const std::uint8_t> b) {
      client_data[id].insert(client_data[id].end(), b.begin(), b.end());
      client->consumed(id, b.size());
    };
    on_client.on_fin = [this](StreamId id) { client_fin.insert(id); };
    on_client.on_closed = [this](StreamId id) { client_closed.insert(id); };
    on_client.on_writable = [this](StreamId id) { client_writable.insert(id); };
    client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip(), settings));
    client->set_handlers(std::move(on_client));
  }

  void pump() {
    for (int i = 0; i < 10000 && (!to_server.empty() || !to_client.empty()); ++i) {
      auto a = std::move(to_server);
      to_server.clear();
      if (!a.empty()) {
        ASSERT_TRUE(server->feed(a));
      }
      auto b = std::move(to_client);
      to_client.clear();
      if (!b.empty()) {
        ASSERT_TRUE(client->feed(b));
      }
    }
  }
};

}

TEST(H2Streams, RefusedConnectClosesBothSides) {
  Streams p;
  p.auto_accept = false;
  p.make();
  p.pump();
  auto id = *p.client->open("127.0.0.1:22");
  p.pump();
  ASSERT_TRUE(p.connects.contains(id));
  p.server->refuse(id, 403);
  p.pump();
  EXPECT_EQ(p.responses[id], 403);
  EXPECT_TRUE(p.client_closed.contains(id));
  EXPECT_TRUE(p.server_closed.contains(id));
  EXPECT_FALSE(p.client->write(id, pattern(10, 12)));
}

TEST(H2Streams, ResetReachesTheOtherSide) {
  Streams p;
  p.make();
  p.pump();
  auto id = *p.client->open("203.0.113.5:80");
  p.pump();
  p.client->reset(id);
  p.pump();
  EXPECT_TRUE(p.server_closed.contains(id));
  EXPECT_TRUE(p.client_closed.contains(id));
}

TEST(H2Streams, SlowReceiverPausesSenderUntilConsumed) {
  Streams p;
  p.server_consumes = false;
  p.make();
  p.pump();
  auto id = *p.client->open("203.0.113.5:80");
  p.pump();
  // The server holds everything it gets: after its first window plus the client's 256 KiB queue
  // the client is told to pause.
  const auto chunk = pattern(65536, 13);
  int writes = 0;
  while (p.client->write(id, chunk) && writes < 200) {
    ++writes;
    p.pump();
  }
  EXPECT_LT(writes, 200);
  p.pump();
  EXPECT_EQ(p.server_data[id].size(), roommate::core::ReceiveLimits{}.first);
  EXPECT_FALSE(p.client_writable.contains(id));
  p.server_consumes = true;
  p.server->consumed(id, p.server_data[id].size());
  p.pump();
  EXPECT_TRUE(p.client_writable.contains(id));
  EXPECT_EQ(p.server_data[id].size(), static_cast<std::size_t>(writes + 1) * chunk.size());
}

// The tunnel's large window must really be in force on both sides: a small one only shows as a slow tunnel
// over long distances.
TEST(H2, TunnelWindowIsLargeInBothDirections) {
  Pair p;
  p.make();
  p.pump();
  const auto chunk = pattern(1u << 20, 5);
  for (auto* from : {p.server.get(), p.client.get()}) {
    int sent = 0;
    while (from->send(chunk) && from->queued() == 0 && sent < 100) {
      ++sent;
    }
    EXPECT_GE(sent, 15);
  }
}

TEST(H2Streams, ServerWithoutConnectHandlerRefusesStreams) {
  std::vector<std::uint8_t> to_server, to_client;
  h2::Http2Callbacks sc;
  sc.send = [&](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
  sc.on_request = [](const h2::Http2Request&) { return true; };
  auto server = std::move(*h2::Http2Session::server(std::move(sc)));
  std::set<StreamId> closed;
  h2::Http2Callbacks cc;
  cc.send = [&](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
  auto client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip()));
  client->set_handlers({.on_closed = [&](StreamId id) { closed.insert(id); }});
  auto id = *client->open("203.0.113.5:80");
  for (int i = 0; i < 5; ++i) {
    auto a = std::move(to_server);
    to_server.clear();
    ASSERT_TRUE(server->feed(a));
    auto b = std::move(to_client);
    to_client.clear();
    ASSERT_TRUE(client->feed(b));
  }
  EXPECT_TRUE(closed.contains(id));
  EXPECT_FALSE(client->ended());
}

TEST(H2Streams, StreamPaddingRidesTheTunnelInTheSameFlush) {
  Streams p;
  h2::Http2Settings s;
  std::vector<std::pair<std::size_t, std::size_t>> asked;
  s.stream_padding = [&asked](std::size_t index, std::size_t n) -> std::size_t {
    asked.emplace_back(index, n);
    return index == 0 ? 1000 - n : 0;
  };
  s.padding_type = 0x2b7e5ad1;
  p.make(s);
  p.pump();
  auto id = p.client->open("203.0.113.5:443");
  ASSERT_TRUE(id);
  p.pump();
  p.server_body.clear();
  const auto hello = pattern(300, 4);
  p.to_server.clear();
  p.client->write(*id, hello);
  // Data and padding leave in one flush: one send, both in it.
  const auto flushed = p.to_server.size();
  EXPECT_GE(flushed, 1000u);
  p.client->write(*id, pattern(50, 5));
  p.pump();
  ASSERT_EQ(asked.size(), 2u);
  EXPECT_EQ(asked[0], std::make_pair(std::size_t{0}, std::size_t{300}));
  EXPECT_EQ(asked[1], std::make_pair(std::size_t{1}, std::size_t{50}));
  auto t = varint::decode(p.server_body);
  ASSERT_TRUE(t);
  EXPECT_EQ(t->value, 0x2b7e5ad1u);
  auto l = varint::decode(std::span(p.server_body).subspan(t->size));
  ASSERT_TRUE(l);
  const std::size_t total = t->size + l->size + l->value;
  EXPECT_EQ(total, p.server_body.size());
  EXPECT_GE(total, 698u);
  EXPECT_LE(total, 700u);
  auto got = p.server_data[*id];
  ASSERT_EQ(got.size(), 350u);
  EXPECT_TRUE(std::equal(hello.begin(), hello.end(), got.begin()));
}

// The carrier is backed up: frames stay in the session. When room opens, tunnel bytes queued after a
// bulk stream's data still go first.
TEST(H2Streams, TunnelGoesBeforeQueuedStreamData) {
  Streams p;
  p.make();
  p.pump();
  auto id = p.client->open("203.0.113.5:443");
  ASSERT_TRUE(id);
  p.pump();
  ASSERT_EQ(p.responses[*id], 200);

  p.client_room = 0;
  const auto bulk = pattern(200000, 3);
  (void)p.client->write(*id, bulk);
  const auto ping = pattern(100, 4);
  ASSERT_TRUE(p.client->send(ping));
  EXPECT_TRUE(p.to_server.empty());

  p.client_room = 20000;
  p.client->resume();
  ASSERT_FALSE(p.to_server.empty());
  EXPECT_LT(p.to_server.size(), 40000u);
  auto first = std::move(p.to_server);
  p.to_server.clear();
  ASSERT_TRUE(p.server->feed(first));
  EXPECT_EQ(p.server_body, ping);
  // A frame is never split, so the room may be overshot by one 16 KiB frame.
  EXPECT_LE(p.server_data[*id].size(), 2u * 16384u);

  p.client_room = SIZE_MAX;
  p.client->resume();
  p.pump();
  EXPECT_EQ(p.server_data[*id], bulk);
}

// A server without a tunnel refuses one, and says yes to a stream only when its owner does.
TEST(H2Streams, PlainServerOpensNoTunnel) {
  std::vector<std::uint8_t> to_server, to_client;
  std::unique_ptr<h2::Http2Session> server;
  std::vector<std::string> asked;
  h2::Http2Callbacks sc;
  sc.send = [&](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
  sc.on_plain_request = [&](StreamId id, const h2::Http2Request& r) {
    asked.push_back(r.method + " " + r.authority);
    server->answer(id, {400, {{"server", "x"}}, "no"});
    const auto sent = to_client.size();
    server->accept(id);
    server->answer(id, {200, {}, "yes"});
    EXPECT_EQ(to_client.size(), sent) << "answered twice";
  };
  server = std::move(*h2::Http2Session::server(std::move(sc)));

  int tunnel = 0;
  h2::Http2Callbacks cc;
  cc.send = [&](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
  cc.on_response = [&](int s) { tunnel = s; };
  auto client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip()));
  ASSERT_TRUE(client->open("site.test:443"));
  ASSERT_TRUE(server->feed(to_server));
  EXPECT_EQ(asked, std::vector<std::string>{"CONNECT site.test:443"});
  ASSERT_TRUE(client->feed(to_client));
  EXPECT_EQ(tunnel, 0);
}

// Two bulk streams share a backed-up carrier: the second does not wait for the first to finish.
TEST(H2Streams, StreamsTakeTurnsOnABackedUpCarrier) {
  Streams p;
  p.make();
  p.pump();
  auto a = p.client->open("203.0.113.5:443");
  auto b = p.client->open("203.0.113.6:443");
  ASSERT_TRUE(a && b);
  p.pump();
  ASSERT_EQ(p.responses[*a], 200);
  ASSERT_EQ(p.responses[*b], 200);

  p.client_room = 0;
  const auto da = pattern(150000, 5);
  const auto db = pattern(150000, 6);
  (void)p.client->write(*a, da);
  (void)p.client->write(*b, db);
  p.client_room = 50000;
  p.client->resume();
  auto first = std::move(p.to_server);
  p.to_server.clear();
  ASSERT_TRUE(p.server->feed(first));
  EXPECT_GT(p.server_data[*a].size(), 10000u);
  EXPECT_GT(p.server_data[*b].size(), 10000u);

  p.client_room = SIZE_MAX;
  p.client->resume();
  p.pump();
  EXPECT_EQ(p.server_data[*a], da);
  EXPECT_EQ(p.server_data[*b], db);
}

// A carrier whose socket takes every batch at once never reports a drain: the session must keep
// sending as long as the carrier says it has room, without waiting for resume().
TEST(H2Streams, CarrierThatNeverBacksUpGetsEverything) {
  Streams p;
  p.make();
  p.pump();
  auto id = p.client->open("203.0.113.5:443");
  ASSERT_TRUE(id);
  p.pump();
  ASSERT_EQ(p.responses[*id], 200);
  p.client_room = 20000;
  p.instant_carrier = true;
  const auto bulk = pattern(200000, 7);
  (void)p.client->write(*id, bulk);
  EXPECT_GT(p.to_server.size(), bulk.size());
  p.pump();
  EXPECT_EQ(p.server_data[*id], bulk);
}
