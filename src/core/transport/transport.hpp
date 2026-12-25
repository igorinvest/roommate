#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace roommate::core::transport {

using Clock = std::chrono::milliseconds;

enum class TransportState : std::uint8_t { ws_only, quic_probing, quic_active, ws_fallback };

enum class Role : std::uint8_t { server, client };

enum class TransportEvent : std::uint8_t {
  offer,
  quic_up,
  quic_failed,
  quic_lost,
  peer_to_ws,
  peer_to_quic,
  tick,
};

enum class Use : std::uint8_t { ws = 1, quic = 2 };

struct TransportConfig {
  Clock retry_min{30'000};
  Clock retry_max{1'800'000};
  Clock probe_timeout{10'000};
  bool quic_enabled = true;
};

struct Actions {
  bool send_offer = false;
  bool start_probe = false;
  bool abort_probe = false;
  bool announce_ws = false;
  bool switched = false;
  Use use = Use::ws;
  std::optional<Clock> wake_at{};
};

class TransportMachine {
public:
  TransportMachine(Role role, TransportConfig cfg, Clock now);

  Actions on(TransportEvent e, Clock now);

  TransportState state() const noexcept { return state_; }
  Use use() const noexcept { return state_ == TransportState::quic_active ? Use::quic : Use::ws; }
  unsigned failures() const noexcept { return failures_; }
  std::optional<Clock> wake_at() const noexcept;
  Actions start(Clock now);

private:
  Clock backoff() const noexcept;
  void enter(TransportState s, Actions& a);
  void fail_probe(Clock now, Actions& a);

  Role role_;
  TransportConfig cfg_;
  TransportState state_ = TransportState::ws_only;
  unsigned failures_ = 0;
  std::optional<Clock> retry_at_;
  std::optional<Clock> probe_deadline_;
};

}
