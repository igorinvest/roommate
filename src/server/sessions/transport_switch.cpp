#include "server/sessions/transport_switch.hpp"

#include <algorithm>

#include "server/fronts/quic_front.hpp"
#include "server/server_core.hpp"

namespace roommate::server {

using core::transport::Actions;
using core::transport::Role;
using core::transport::TransportConfig;
using core::transport::TransportEvent;
using core::transport::TransportMachine;
using core::transport::TransportState;
using core::transport::Use;
using log::Event;
using log::Field;
using log::Level;

TransportConfig TransportSwitch::config(bool can_use_quic) const {
  TransportConfig c;
  c.quic_enabled = can_use_quic && server_.quic() != nullptr;
  if (const auto& quic = server_.settings().quic) {
    c.retry_min = std::chrono::seconds(quic->retry_min_s);
    c.retry_max = std::chrono::seconds(quic->retry_max_s);
    c.probe_timeout = std::chrono::seconds(quic->probe_timeout_s);
  }
  return c;
}

void TransportSwitch::attach(Session& s, std::unique_ptr<core::Pipe> pipe, SendMessage control, bool resumed,
                             bool can_use_quic) {
  if (s.expiry) {
    s.expiry->stop();
  }
  s.detached = false;
  s.control = std::move(control);
  s.ws_pipe = std::move(pipe);
  if (!s.wake) {
    s.wake = std::make_unique<core::Timer>(server_.loop());
  }
  if (resumed && can_use_quic && s.machine && s.machine->state() == TransportState::quic_active) {
    return;
  }
  s.tunnel->set_pipe(s.ws_pipe.get());
  if (s.quic != nullptr && server_.quic() != nullptr) {
    server_.quic()->detach(s);
    s.tunnel->set_pipe(s.ws_pipe.get());
  }
  const auto now = server_.loop().now();
  s.machine = std::make_unique<TransportMachine>(Role::server, config(can_use_quic), now);
  apply(s, s.machine->start(now));
}

void TransportSwitch::detach(Session& s) {
  s.control = nullptr;
  if (s.tunnel->pipe() == s.ws_pipe.get()) {
    s.tunnel->set_pipe(nullptr);
  }
  s.ws_pipe.reset();
  s.detached = true;
  s.detached_at = server_.loop().now();
  if (s.wake) {
    s.wake->stop();
  }
  if (!s.expiry) {
    s.expiry = std::make_unique<core::Timer>(server_.loop());
  }
  s.expiry->start(std::chrono::seconds(server_.settings().resume_window_s), [this, id = s.id] {
    // Not from the timer itself: closing the session destroys it.
    server_.loop().post([this, id] { close_unless_back(id); });
  });
}

void TransportSwitch::close_unless_back(const core::auth::SessionId& id) {
  if (Session* s = server_.sessions().find(id); s != nullptr && s->detached) {
    server_.sessions().close(*s);
  }
}

void TransportSwitch::on_event(Session& s, TransportEvent e) {
  if (s.machine) {
    apply(s, s.machine->on(e, server_.loop().now()));
  }
}

void TransportSwitch::apply(Session& s, const Actions& a) {
  if (a.abort_probe && server_.quic() != nullptr) {
    server_.quic()->detach(s);
  }
  const bool use_quic = a.use == Use::quic && s.quic_pipe != nullptr;
  s.tunnel->set_pipe(use_quic ? s.quic_pipe.get() : s.ws_pipe.get());
  if (a.switched) {
    server_.log(Level::info, Event::transport_switched, {{Field::transport, a.use}});
  }
  if (a.announce_ws && s.control) {
    s.control(core::proto::to_ws(core::proto::SwitchReason::fallback));
  }
  if (a.send_offer && s.control && server_.quic() != nullptr) {
    if (auto offer = server_.quic()->offer(s)) {
      s.control(*offer);
    }
  }
  if (s.wake) {
    wake_at(s, a.wake_at);
  }
}

void TransportSwitch::wake_at(Session& s, std::optional<std::chrono::milliseconds> when) {
  if (!when) {
    s.wake->stop();
    return;
  }
  const auto delay = std::max(*when - server_.loop().now(), std::chrono::milliseconds{0});
  s.wake->start(delay, [this, &s] { on_event(s, TransportEvent::tick); });
}

}
