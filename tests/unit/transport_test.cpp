#include <gtest/gtest.h>

#include <vector>

#include "core/transport/transport.hpp"

using namespace roommate::core::transport;
using namespace std::chrono_literals;

namespace {

struct Step {
  TransportEvent event;
  Clock at;
  TransportState state;
  Use use;
  bool send_offer = false;
  bool start_probe = false;
  bool abort_probe = false;
  bool announce_ws = false;
  bool switched = false;
};

struct Case {
  const char* name;
  Role role;
  TransportState start_state;
  std::vector<Step> steps;
};

TransportConfig cfg() {
  TransportConfig c;
  c.retry_min = 30'000ms;
  c.retry_max = 1'800'000ms;
  c.probe_timeout = 10'000ms;
  return c;
}

TransportMachine at_state(Role role, TransportState s) {
  TransportMachine m(role, cfg(), 0ms);
  m.start(0ms);
  switch (s) {
    case TransportState::ws_only:
      if (role == Role::server) {
        m.on(TransportEvent::quic_failed, 0ms);
      }
      break;
    case TransportState::quic_probing:
      if (role == Role::client) {
        m.on(TransportEvent::offer, 0ms);
      }
      break;
    case TransportState::quic_active:
      if (role == Role::client) {
        m.on(TransportEvent::offer, 0ms);
      }
      m.on(TransportEvent::quic_up, 0ms);
      break;
    case TransportState::ws_fallback:
      if (role == Role::client) {
        m.on(TransportEvent::offer, 0ms);
      }
      m.on(TransportEvent::quic_up, 0ms);
      m.on(TransportEvent::quic_lost, 0ms);
      break;
  }
  EXPECT_EQ(m.state(), s);
  return m;
}

const std::vector<Case> cases = {
    {"client offer starts probe", Role::client, TransportState::ws_only,
     {{TransportEvent::offer, 1ms, TransportState::quic_probing, Use::ws, false, true}}},
    {"client probe up switches to quic", Role::client, TransportState::quic_probing,
     {{TransportEvent::quic_up, 1ms, TransportState::quic_active, Use::quic, false, false, false, false, true}}},
    {"client probe failure aborts and waits", Role::client, TransportState::quic_probing,
     {{TransportEvent::quic_failed, 1ms, TransportState::ws_only, Use::ws, false, false, true}}},
    {"client probe timeout aborts", Role::client, TransportState::quic_probing,
     {{TransportEvent::tick, 9'999ms, TransportState::quic_probing, Use::ws},
      {TransportEvent::tick, 10'000ms, TransportState::ws_only, Use::ws, false, false, true}}},
    {"client second offer while probing ignored", Role::client, TransportState::quic_probing,
     {{TransportEvent::offer, 1ms, TransportState::quic_probing, Use::ws}}},
    {"client loss falls back and announces", Role::client, TransportState::quic_active,
     {{TransportEvent::quic_lost, 1ms, TransportState::ws_fallback, Use::ws, false, false, false, true, true}}},
    {"client peer to ws falls back without announcing", Role::client, TransportState::quic_active,
     {{TransportEvent::peer_to_ws, 1ms, TransportState::ws_fallback, Use::ws, false, false, true, false, true}}},
    {"client offer in fallback probes again", Role::client, TransportState::ws_fallback,
     {{TransportEvent::offer, 1ms, TransportState::quic_probing, Use::ws, false, true}}},
    {"client never sends offers", Role::client, TransportState::ws_fallback,
     {{TransportEvent::tick, 10'000'000ms, TransportState::ws_fallback, Use::ws}}},
    {"client quic up while active is no-op", Role::client, TransportState::quic_active,
     {{TransportEvent::quic_up, 1ms, TransportState::quic_active, Use::quic}}},
    {"client peer to quic is informational", Role::client, TransportState::ws_only,
     {{TransportEvent::peer_to_quic, 1ms, TransportState::ws_only, Use::ws}}},
    {"server offer is ignored", Role::server, TransportState::ws_only, {{TransportEvent::offer, 1ms, TransportState::ws_only, Use::ws}}},
    {"server probing up switches", Role::server, TransportState::quic_probing,
     {{TransportEvent::quic_up, 5ms, TransportState::quic_active, Use::quic, false, false, false, false, true}}},
    {"server probe timeout then retry after 30 s", Role::server, TransportState::quic_probing,
     {{TransportEvent::tick, 10'000ms, TransportState::ws_only, Use::ws, false, false, true},
      {TransportEvent::tick, 39'999ms, TransportState::ws_only, Use::ws},
      {TransportEvent::tick, 40'000ms, TransportState::quic_probing, Use::ws, true}}},
    {"server late quic up in ws_only is accepted", Role::server, TransportState::ws_only,
     {{TransportEvent::quic_up, 1ms, TransportState::quic_active, Use::quic, false, false, false, false, true}}},
    {"server loss falls back, retries after 30 s", Role::server, TransportState::quic_active,
     {{TransportEvent::quic_lost, 100ms, TransportState::ws_fallback, Use::ws, false, false, false, true, true},
      {TransportEvent::tick, 30'099ms, TransportState::ws_fallback, Use::ws},
      {TransportEvent::tick, 30'100ms, TransportState::quic_probing, Use::ws, true}}},
    {"server peer to ws in probing is ignored", Role::server, TransportState::quic_probing,
     {{TransportEvent::peer_to_ws, 1ms, TransportState::quic_probing, Use::ws}}},
};

}

TEST(TransportMachine, Table) {
  for (const auto& c : cases) {
    SCOPED_TRACE(c.name);
    TransportMachine m = at_state(c.role, c.start_state);
    for (const auto& s : c.steps) {
      auto a = m.on(s.event, s.at);
      EXPECT_EQ(m.state(), s.state);
      EXPECT_EQ(a.use, s.use);
      EXPECT_EQ(m.use(), s.use);
      EXPECT_EQ(a.send_offer, s.send_offer);
      EXPECT_EQ(a.start_probe, s.start_probe);
      EXPECT_EQ(a.abort_probe, s.abort_probe);
      EXPECT_EQ(a.announce_ws, s.announce_ws);
      EXPECT_EQ(a.switched, s.switched);
    }
  }
}

TEST(TransportMachine, ServerStartsWithOffer) {
  TransportMachine m(Role::server, cfg(), 0ms);
  auto a = m.start(0ms);
  EXPECT_TRUE(a.send_offer);
  EXPECT_EQ(m.state(), TransportState::quic_probing);
  EXPECT_EQ(a.wake_at, 10'000ms);
}

TEST(TransportMachine, ClientStartsQuiet) {
  TransportMachine m(Role::client, cfg(), 0ms);
  auto a = m.start(0ms);
  EXPECT_FALSE(a.send_offer);
  EXPECT_EQ(m.state(), TransportState::ws_only);
  EXPECT_FALSE(a.wake_at);
}

TEST(TransportMachine, QuicDisabledNeverLeavesWs) {
  TransportConfig c = cfg();
  c.quic_enabled = false;
  for (Role r : {Role::server, Role::client}) {
    TransportMachine m(r, c, 0ms);
    EXPECT_FALSE(m.start(0ms).send_offer);
    EXPECT_FALSE(m.on(TransportEvent::offer, 1ms).start_probe);
    EXPECT_FALSE(m.on(TransportEvent::tick, 100'000'000ms).send_offer);
    EXPECT_EQ(m.state(), TransportState::ws_only);
  }
}

TEST(TransportMachine, ServerBackoffDoublesToCap) {
  TransportMachine m(Role::server, cfg(), 0ms);
  m.start(0ms);
  Clock now = 0ms;
  std::vector<Clock> gaps;
  for (int i = 0; i < 9; ++i) {
    now += 10'000ms;
    auto a = m.on(TransportEvent::tick, now);
    ASSERT_EQ(m.state(), TransportState::ws_only);
    ASSERT_TRUE(a.wake_at);
    gaps.push_back(*a.wake_at - now);
    now = *a.wake_at;
    a = m.on(TransportEvent::tick, now);
    ASSERT_TRUE(a.send_offer);
  }
  const std::vector<Clock> want = {30'000ms,  60'000ms,    120'000ms,   240'000ms,  480'000ms,
                                   960'000ms, 1'800'000ms, 1'800'000ms, 1'800'000ms};
  EXPECT_EQ(gaps, want);
}

TEST(TransportMachine, SuccessResetsBackoff) {
  TransportMachine m(Role::server, cfg(), 0ms);
  m.start(0ms);
  m.on(TransportEvent::quic_failed, 1ms);
  m.on(TransportEvent::tick, 30'001ms);
  m.on(TransportEvent::quic_failed, 30'002ms);
  EXPECT_EQ(m.failures(), 2u);
  m.on(TransportEvent::quic_up, 40'000ms);
  EXPECT_EQ(m.failures(), 0u);
  auto a = m.on(TransportEvent::quic_lost, 50'000ms);
  EXPECT_EQ(a.wake_at, 80'000ms);
}
