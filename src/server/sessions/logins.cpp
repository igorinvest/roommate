#include "server/sessions/logins.hpp"

#include <algorithm>

#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "server/server_core.hpp"

namespace roommate::server {

using log::Event;
using log::Field;
using log::Level;
namespace proto = core::proto;

namespace {

std::string b64(std::span<const std::uint8_t> b) { return core::base64::encode(b, true); }

}

void Logins::send(Link& l, const proto::Message& m) { l.send_text(proto::encode(m)); }

void Logins::reject(Link& l) {
  if (l.state != ConnState::closed) {
    end(l, proto::ErrorCode::session_invalid);
  }
}

void Logins::end(Link& l, proto::ErrorCode why) {
  l.state = ConnState::closed;
  send(l, proto::ErrorMessage{static_cast<std::uint32_t>(why)});
  l.end();
}

void Logins::login_failed(Link& l, LoginFailure why) {
  server_.counters().logins_rejected.add();
  server_.log(Level::info, Event::login_rejected, {{Field::reason, why}});
  reject(l);
}

void Logins::on_text(Link& l, std::string_view text) {
  auto m = proto::decode(text);
  if (!m) {
    server_.counters().logins_rejected.add();
    reject(l);
    return;
  }
  switch (l.state) {
    case ConnState::await_connect:
      connect(l, *m);
      return;
    case ConnState::await_auth:
      authenticate(l, *m);
      return;
    case ConnState::tunnel:
      control(l, *m);
      return;
    case ConnState::closed:
      return;
  }
}

void Logins::connect(Link& l, proto::Message& msg) {
  auto* c = std::get_if<proto::Connect>(&msg);
  if (c == nullptr || !core::auth::valid_token_format(c->token)) {
    login_failed(l, LoginFailure::token);
    return;
  }
  l.token = c->token;
  if (c->resume_session_id) {
    auto r = core::base64::decode(*c->resume_session_id);
    if (r && r->size() == core::auth::session_id_size) {
      core::auth::SessionId id{};
      std::copy(r->begin(), r->end(), id.begin());
      l.resume = id;
    }
  }
  l.user = server_.hooks().auth->lookup(l.token);
  core::crypto::random_bytes(l.nonce);
  l.state = ConnState::await_auth;
  send(l, proto::Challenge{b64(l.nonce)});
}

void Logins::authenticate(Link& l, proto::Message& msg) {
  auto* a = std::get_if<proto::Auth>(&msg);
  auto proof = a != nullptr ? core::base64::decode(a->proof) : core::Result<std::vector<std::uint8_t>>{};
  const bool ok = a != nullptr && proof && l.user && l.user->enabled &&
                  core::auth::verify_login(l.user->secret, l.nonce, l.token, *proof);
  if (!ok) {
    login_failed(l, LoginFailure::proof);
    return;
  }
  server_.counters().logins_ok.add();
  if (Session* s = l.resume ? server_.sessions().resume(*l.user, *l.resume) : nullptr) {
    take_over(l, *s);
    start(l, *s, true);
    return;
  }
  if (!server_.sessions().make_room(*l.user)) {
    end(l, proto::ErrorCode::too_many_devices);
    return;
  }
  Session* s = server_.sessions().open(*l.user);
  if (s == nullptr) {
    end(l, proto::ErrorCode::pool_exhausted);
    return;
  }
  start(l, *s, false);
}

void Logins::take_over(Link& l, Session& s) {
  auto it = owners_.find(&s);
  if (it == owners_.end() || it->second == &l) {
    return;
  }
  Link* old = it->second;
  old->session = nullptr;
  old->state = ConnState::closed;
  old->detach_pipe();
  owners_.erase(it);
  server_.transports().detach(s);
  old->end();
}

void Logins::start(Link& l, Session& s, bool resumed) {
  l.session = &s;
  l.token.clear();
  l.state = ConnState::tunnel;
  owners_[&s] = &l;
  proto::SessionInfo out;
  out.session_id = b64(s.id);
  for (auto d : server_.routing().dns()) {
    out.dns.push_back(d.str());
  }
  out.mtu = server_.settings().mtu;
  out.streams = l.streams();
  send(l, out);
  server_.transports().attach(
      s, l.make_pipe(), [this, &l](const proto::Message& m) { send(l, m); }, resumed, l.can_use_quic());
  const core::capsule::AssignedAddress addr{0, core::capsule::IpAddress::v4(s.ip), 32};
  s.tunnel->send_address_assign(std::span(&addr, 1));
  s.tunnel->send_routes(server_.routing().routes(s.selection));
  if (server_.settings().ways) {
    send(l, *server_.settings().ways);
  }
  if (auto catalog = server_.routing().announcement()) {
    send(l, *catalog);
  }
}

void Logins::control(Link& l, proto::Message& msg) {
  if (auto* p = std::get_if<proto::Ping>(&msg)) {
    send(l, proto::Pong{p->id, p->padding});
  } else if (auto* sw = std::get_if<proto::SwitchTransport>(&msg); sw != nullptr && sw->to == proto::switch_to_ws) {
    server_.transports().on_event(*l.session, core::transport::TransportEvent::peer_to_ws);
  } else if (auto* cr = std::get_if<proto::CatalogRequest>(&msg)) {
    if (auto cat = server_.routing().catalog(cr->version)) {
      send(l, *cat);
    }
  } else if (auto* rs = std::get_if<proto::RouteSelect>(&msg)) {
    if (server_.routing().listed()) {
      server_.routing().choose(l.session->selection, rs->services);
      l.session->tunnel->send_routes(server_.routing().routes(l.session->selection));
    }
  }
}

void Logins::on_binary(Link& l, std::span<const std::uint8_t> data) {
  if (l.state != ConnState::tunnel || l.session == nullptr) {
    server_.counters().logins_rejected.add();
    reject(l);
    return;
  }
  (void)l.session->tunnel->on_message(data);
}

void Logins::revoke(Session& s) {
  auto it = owners_.find(&s);
  if (it == owners_.end()) {
    return;
  }
  Link* l = it->second;
  owners_.erase(it);
  l->session = nullptr;
  l->detach_pipe();
  server_.transports().detach(s);
  reject(*l);
}

void Logins::on_close(Link& l) {
  l.state = ConnState::closed;
  if (l.session == nullptr) {
    return;
  }
  l.detach_pipe();
  if (auto it = owners_.find(l.session); it != owners_.end() && it->second == &l) {
    owners_.erase(it);
  }
  server_.transports().detach(*l.session);
  l.session = nullptr;
}

}
