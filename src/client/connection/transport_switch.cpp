#include "client/connection/transport_switch.hpp"

#include <algorithm>

namespace roommate::client {

using core::transport::Actions;
using core::transport::Role;
using core::transport::TransportConfig;
using core::transport::TransportEvent;
using core::transport::TransportMachine;
using core::transport::Use;

TransportSwitch::TransportSwitch(core::Loop& loop, const ClientSettings& settings, core::Tunnel& tunnel,
                                 StreamRouting& streams, std::function<void(int)> protect, Hooks hooks)
    : loop_(loop),
      settings_(settings),
      tunnel_(tunnel),
      streams_(streams),
      hooks_(std::move(hooks)),
      machine_(new_machine()),
      wake_(loop),
      quic_(loop, std::move(protect),
            QuicPath::Callbacks{.up = [this] { on_event(TransportEvent::quic_up); },
                                .closed = [this] { on_quic_closed(); },
                                .capsule = [this](core::capsule::View v) { (void)tunnel_.on_capsule(v); },
                                .datagram = [this](std::span<const std::uint8_t> d) { (void)tunnel_.on_datagram(d); },
                                .failed = [this](core::Errc e) { hooks_.quic_failed(e); },
                                .gone = [this] { streams_.drop_quic(); }}) {}

TransportMachine TransportSwitch::new_machine() const {
  TransportConfig config;
  config.quic_enabled = settings_.quic;
  return TransportMachine(Role::client, config, loop_.now());
}

void TransportSwitch::attach(WsClient& ws, bool resumed, bool streams_offered, unsigned mtu) {
  mtu_ = mtu;
  ws_pipe_ = std::make_unique<core::WsPipe>(
      loop_, [&ws](std::span<const std::uint8_t> bytes) { return ws.send_binary(bytes); }, settings_.padding_type);
  streams_.start_ws(settings_.stream_data && streams_offered ? ws.streams() : nullptr, mtu);
  if (!resumed) {
    quic_.close();
    machine_ = new_machine();
  }
  apply(Actions{.use = machine_.use(), .wake_at = machine_.wake_at()});
}

void TransportSwitch::detach() {
  streams_.stop_ws();
  if (tunnel_.pipe() == ws_pipe_.get()) {
    tunnel_.set_pipe(nullptr);
  }
  ws_pipe_.reset();
  if (!quic_active()) {
    quic_.close();
    wake_.stop();
  }
}

void TransportSwitch::restart() {
  const bool switched = quic_active();
  quic_.close();
  machine_ = new_machine();
  apply(Actions{.switched = switched, .use = Use::ws});
}

void TransportSwitch::on_offer(const core::proto::UdpOffer& offer, const QuicLogin& login) {
  auto actions = machine_.on(TransportEvent::offer, loop_.now());
  if (actions.start_probe && !quic_.start(offer, login)) {
    actions = machine_.on(TransportEvent::quic_failed, loop_.now());
  }
  apply(actions);
}

void TransportSwitch::on_event(TransportEvent e) { apply(machine_.on(e, loop_.now())); }

void TransportSwitch::on_quic_closed() {
  const bool active = quic_active();
  tunnel_.set_pipe(ws_pipe_.get());
  quic_.drop();
  on_event(active ? TransportEvent::quic_lost : TransportEvent::quic_failed);
}

void TransportSwitch::apply(const Actions& a) {
  if (a.abort_probe) {
    quic_.close();
  }
  if (a.use == Use::quic && quic_.pipe() != nullptr) {
    tunnel_.set_pipe(quic_.pipe());
    use_ = Use::quic;
  } else {
    tunnel_.set_pipe(ws_pipe_.get());
    use_ = Use::ws;
  }
  if (a.switched) {
    hooks_.switched();
  }
  if (a.announce_ws) {
    hooks_.send(core::proto::to_ws(core::proto::SwitchReason::fallback));
  }
  if (a.wake_at) {
    const auto delay = std::max(*a.wake_at - loop_.now(), std::chrono::milliseconds{0});
    wake_.start(delay, [this] { on_event(TransportEvent::tick); });
  } else {
    wake_.stop();
  }
  streams_.prefer_quic(use_ == Use::quic);
  // A REALITY client gets no offers, so it has no QUIC connection to carry streams.
  if (!settings_.reality) {
    const bool carries = quic_.pipe() != nullptr && settings_.stream_data && quic_.streams_offered();
    streams_.use_quic(carries ? quic_.conn() : nullptr, mtu_);
  }
}

void TransportSwitch::stop(bool graceful) {
  wake_.stop();
  tunnel_.set_pipe(nullptr);
  if (graceful) {
    quic_.close();
  } else {
    quic_.drop();
  }
  ws_pipe_.reset();
  streams_.stop_ws();
}

}
