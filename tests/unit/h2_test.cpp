#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "core/h2/h2.hpp"
#include "core/base/varint.hpp"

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

TEST(H2, ExtendedConnectCarriesBodyBothWays) {
  Pair p;
  p.make();
  const auto hello = pattern(100, 1);
  ASSERT_TRUE(p.client->send(hello));  // before the response: sent with the request
  p.pump();
  ASSERT_EQ(p.requests.size(), 1u);
  EXPECT_EQ(p.requests[0].method, "CONNECT");
  EXPECT_EQ(p.requests[0].protocol, "connect-ip");
  EXPECT_EQ(p.requests[0].path, h2::connect_ip_path);
  EXPECT_EQ(p.requests[0].authority, "example.com");
  EXPECT_EQ(p.status, 200);
  EXPECT_EQ(p.server_got, hello);

  const auto down = pattern(3u << 20, 2);
  const auto up = pattern(2u << 20, 3);
  for (std::size_t off = 0; off < down.size(); off += 50000) {
    ASSERT_TRUE(p.server->send(std::span(down).subspan(off, std::min<std::size_t>(50000, down.size() - off))));
  }
  for (std::size_t off = 0; off < up.size(); off += 70000) {
    ASSERT_TRUE(p.client->send(std::span(up).subspan(off, std::min<std::size_t>(70000, up.size() - off))));
  }
  p.pump(16384);
  EXPECT_EQ(p.client_got, down);
  std::vector<std::uint8_t> want_up = hello;
  want_up.insert(want_up.end(), up.begin(), up.end());
  EXPECT_EQ(p.server_got, want_up);
  EXPECT_EQ(p.client_ends, 0);
  EXPECT_EQ(p.server_ends, 0);
}

TEST(H2, FlowControlKeepsDataFlowingPastTheWindow) {
  Pair p;
  p.make();
  p.pump();
  // 40 MiB is more than twice the 16 MiB window: needs WINDOW_UPDATEs to get through.
  const auto chunk = pattern(1u << 20, 4);
  std::size_t sent = 0;
  for (int round = 0; round < 200 && sent < (40u << 20); ++round) {
    while (sent < (40u << 20) && p.server->send(chunk)) {
      sent += chunk.size();
    }
    p.pump(65536);
  }
  EXPECT_EQ(sent, 40u << 20);
  EXPECT_EQ(p.client_got.size(), sent);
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
  std::map<std::int32_t, std::string> connects;
  std::map<std::int32_t, int> responses;
  std::map<std::int32_t, std::vector<std::uint8_t>> server_data, client_data;
  std::set<std::int32_t> server_fin, client_fin, server_closed, client_closed, client_writable;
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
    sc.on_connect = [this](std::int32_t id, std::string_view a) {
      connects[id] = std::string(a);
      if (auto_accept) {
        server->accept(id);
      }
    };
    sc.on_stream_data = [this](std::int32_t id, std::span<const std::uint8_t> b) {
      server_data[id].insert(server_data[id].end(), b.begin(), b.end());
      if (server_consumes) {
        server->consumed(id, b.size());
      }
    };
    sc.on_stream_fin = [this](std::int32_t id) { server_fin.insert(id); };
    sc.on_stream_closed = [this](std::int32_t id) { server_closed.insert(id); };
    server = std::move(*h2::Http2Session::server(std::move(sc), settings));

    h2::Http2Callbacks cc;
    cc.send = [this](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
    // A carrier that holds what it was given until pump() delivers it.
    cc.send_room = [this]() -> std::size_t {
      if (client_room == SIZE_MAX || instant_carrier) {
        return client_room;
      }
      return to_server.size() < client_room ? client_room - to_server.size() : 0;
    };
    cc.on_connect_response = [this](std::int32_t id, int s) { responses[id] = s; };
    cc.on_stream_data = [this](std::int32_t id, std::span<const std::uint8_t> b) {
      client_data[id].insert(client_data[id].end(), b.begin(), b.end());
      client->consumed(id, b.size());
    };
    cc.on_stream_fin = [this](std::int32_t id) { client_fin.insert(id); };
    cc.on_stream_closed = [this](std::int32_t id) { client_closed.insert(id); };
    cc.on_stream_writable = [this](std::int32_t id) { client_writable.insert(id); };
    client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip(), settings));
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

TEST(H2Streams, ConnectCarriesDataAndHalfCloses) {
  Streams p;
  p.make();
  p.pump();
  auto id = p.client->open("203.0.113.5:443");
  ASSERT_TRUE(id);
  p.pump();
  EXPECT_EQ(p.connects[*id], "203.0.113.5:443");
  EXPECT_EQ(p.responses[*id], 200);
  EXPECT_EQ(p.client->streams(), 1u);

  const auto up = pattern(300000, 9);
  const auto down = pattern(500000, 10);
  EXPECT_TRUE(p.client->write(*id, std::span(up).first(1000)));
  p.client->write(*id, std::span(up).subspan(1000));
  p.server->write(*id, down);
  p.pump();
  EXPECT_EQ(p.server_data[*id], up);
  EXPECT_EQ(p.client_data[*id], down);

  // Half-close: client is done sending, the server can still answer.
  p.client->finish(*id);
  p.pump();
  EXPECT_TRUE(p.server_fin.contains(*id));
  EXPECT_FALSE(p.server_closed.contains(*id));
  p.server->write(*id, pattern(10, 11));
  p.server->finish(*id);
  p.pump();
  EXPECT_EQ(p.client_data[*id].size(), down.size() + 10);
  EXPECT_TRUE(p.client_fin.contains(*id));
  EXPECT_TRUE(p.client_closed.contains(*id));
  EXPECT_TRUE(p.server_closed.contains(*id));
  EXPECT_EQ(p.client->streams(), 0u);
  EXPECT_EQ(p.server->streams(), 0u);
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
  // The server holds everything it gets: after its 1 MiB stream window plus the client's 256 KiB queue
  // the client is told to pause.
  const auto chunk = pattern(65536, 13);
  int writes = 0;
  while (p.client->write(id, chunk) && writes < 200) {
    ++writes;
    p.pump();
  }
  EXPECT_LT(writes, 200);
  p.pump();
  EXPECT_EQ(p.server_data[id].size(), 1u << 20);
  EXPECT_FALSE(p.client_writable.contains(id));
  p.server->consumed(id, p.server_data[id].size());
  p.pump();
  EXPECT_TRUE(p.client_writable.contains(id));
  EXPECT_EQ(p.server_data[id].size(), static_cast<std::size_t>(writes + 1) * chunk.size());
}

TEST(H2Streams, ManyStreamsAndTheTunnelShareTheConnection) {
  Streams p;
  p.make();
  p.pump();
  std::vector<std::int32_t> ids;
  for (int i = 0; i < 50; ++i) {
    ids.push_back(*p.client->open("203.0.113.5:" + std::to_string(1000 + i)));
  }
  ASSERT_TRUE(p.client->send(pattern(5000, 14)));
  p.pump();
  for (int i = 0; i < 50; ++i) {
    EXPECT_EQ(p.connects[ids[static_cast<std::size_t>(i)]], "203.0.113.5:" + std::to_string(1000 + i));
    p.server->write(ids[static_cast<std::size_t>(i)], pattern(20000, static_cast<std::uint8_t>(i)));
  }
  p.pump();
  for (int i = 0; i < 50; ++i) {
    EXPECT_EQ(p.client_data[ids[static_cast<std::size_t>(i)]], pattern(20000, static_cast<std::uint8_t>(i)));
  }
  // Closing streams leaves the tunnel up.
  for (auto id : ids) {
    p.client->reset(id);
  }
  p.pump();
  EXPECT_EQ(p.server->streams(), 0u);
  EXPECT_TRUE(p.client->send(pattern(10, 15)));
  EXPECT_FALSE(p.client->ended());
  EXPECT_FALSE(p.server->ended());
}

TEST(H2Streams, ServerWithoutConnectHandlerRefusesStreams) {
  std::vector<std::uint8_t> to_server, to_client;
  h2::Http2Callbacks sc;
  sc.send = [&](std::span<const std::uint8_t> b) { to_client.insert(to_client.end(), b.begin(), b.end()); };
  sc.on_request = [](const h2::Http2Request&) { return true; };
  auto server = std::move(*h2::Http2Session::server(std::move(sc)));
  std::set<std::int32_t> closed;
  h2::Http2Callbacks cc;
  cc.send = [&](std::span<const std::uint8_t> b) { to_server.insert(to_server.end(), b.begin(), b.end()); };
  cc.on_stream_closed = [&](std::int32_t id) { closed.insert(id); };
  auto client = std::move(*h2::Http2Session::client(std::move(cc), connect_ip()));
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
