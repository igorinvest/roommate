#include "core/transport/transport.hpp"

#include <algorithm>

namespace roommate::core::transport {

TransportMachine::TransportMachine(Role role, TransportConfig cfg, Clock now) : role_(role), cfg_(cfg) { (void)now; }

Clock TransportMachine::backoff() const noexcept {
  const unsigned n = failures_ == 0 ? 0 : failures_ - 1;
  Clock d = cfg_.retry_min;
  for (unsigned i = 0; i < n && d < cfg_.retry_max; ++i) {
    d *= 2;
  }
  return std::min(d, cfg_.retry_max);
}

std::optional<Clock> TransportMachine::wake_at() const noexcept {
  std::optional<Clock> w;
  if (state_ == TransportState::quic_probing && probe_deadline_) {
    w = probe_deadline_;
  }
  if (role_ == Role::server && (state_ == TransportState::ws_only || state_ == TransportState::ws_fallback) &&
      retry_at_) {
    w = w ? std::min(*w, *retry_at_) : retry_at_;
  }
  return w;
}

void TransportMachine::enter(TransportState s, Actions& a) {
  const bool was_quic = state_ == TransportState::quic_active;
  state_ = s;
  if (was_quic != (s == TransportState::quic_active)) {
    a.switched = true;
  }
}

void TransportMachine::fail_probe(Clock now, Actions& a) {
  ++failures_;
  probe_deadline_.reset();
  retry_at_ = now + backoff();
  a.abort_probe = true;
  enter(TransportState::ws_only, a);
}

Actions TransportMachine::start(Clock now) {
  Actions a;
  if (role_ == Role::server && cfg_.quic_enabled) {
    a.send_offer = true;
    probe_deadline_ = now + cfg_.probe_timeout;
    enter(TransportState::quic_probing, a);
  }
  a.use = use();
  a.wake_at = wake_at();
  return a;
}

Actions TransportMachine::on(TransportEvent e, Clock now) {
  Actions a;
  switch (e) {
    case TransportEvent::offer:
      if (role_ == Role::client && cfg_.quic_enabled &&
          (state_ == TransportState::ws_only || state_ == TransportState::ws_fallback)) {
        a.start_probe = true;
        probe_deadline_ = now + cfg_.probe_timeout;
        enter(TransportState::quic_probing, a);
      }
      break;
    case TransportEvent::quic_up:
      if (state_ != TransportState::quic_active) {
        failures_ = 0;
        probe_deadline_.reset();
        retry_at_.reset();
        enter(TransportState::quic_active, a);
      }
      break;
    case TransportEvent::quic_failed:
      if (state_ == TransportState::quic_probing) {
        fail_probe(now, a);
      }
      break;
    case TransportEvent::quic_lost:
    case TransportEvent::peer_to_ws:
      if (state_ == TransportState::quic_active) {
        failures_ = 1;
        retry_at_ = now + backoff();
        a.announce_ws = e == TransportEvent::quic_lost;
        a.abort_probe = e == TransportEvent::peer_to_ws;
        enter(TransportState::ws_fallback, a);
      }
      break;
    case TransportEvent::peer_to_quic:
      break;
    case TransportEvent::tick:
      if (state_ == TransportState::quic_probing && probe_deadline_ && now >= *probe_deadline_) {
        fail_probe(now, a);
      }
      if (role_ == Role::server && cfg_.quic_enabled &&
          (state_ == TransportState::ws_only || state_ == TransportState::ws_fallback) && retry_at_ &&
          now >= *retry_at_) {
        retry_at_.reset();
        a.send_offer = true;
        probe_deadline_ = now + cfg_.probe_timeout;
        enter(TransportState::quic_probing, a);
      }
      break;
  }
  a.use = use();
  a.wake_at = wake_at();
  return a;
}

}
