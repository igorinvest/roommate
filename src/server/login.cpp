#include "server/login.hpp"

#include <algorithm>

#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"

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
  if (l.state == ConnState::closed) {
    return;
  }
  l.state = ConnState::closed;
  send(l, proto::ErrorMessage{static_cast<std::uint32_t>(proto::ErrorCode::session_invalid)});
  l.end();
}

void Logins::on_text(Link& l, std::string_view text) {
  auto m = proto::decode(text);
  if (!m) {
    shard_.count_login(false);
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
    shard_.count_login(false);
    shard_.log(Level::info, Event::login_rejected, {{Field::reason, std::int64_t{1}}});
    reject(l);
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
  l.user = shard_.hooks().auth->lookup(l.token);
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
    shard_.count_login(false);
    shard_.log(Level::info, Event::login_rejected, {{Field::reason, std::int64_t{2}}});
    reject(l);
    return;
  }
  shard_.count_login(true);
  Session* s = l.resume ? shard_.resume_session(*l.user, *l.resume) : nullptr;
  const bool resumed = s != nullptr;
  if (resumed) {
    if (auto it = owners_.find(s); it != owners_.end() && it->second != &l) {
      Link* old = it->second;
      old->session = nullptr;
      old->state = ConnState::closed;
      old->detach_pipe();
      owners_.erase(it);
      shard_.detach_ws(*s);
      old->end();
    }
  } else {
    s = shard_.open_session(*l.user);
  }
  if (s == nullptr) {
    l.state = ConnState::closed;
    send(l, proto::ErrorMessage{static_cast<std::uint32_t>(proto::ErrorCode::pool_exhausted)});
    l.end();
    return;
  }
  l.session = s;
  l.token.clear();
  l.state = ConnState::tunnel;
  owners_[s] = &l;
  proto::SessionInfo out;
  out.session_id = b64(s->id);
  for (auto d : shard_.dns_for()) {
    out.dns.push_back(d.str());
  }
  out.mtu = shard_.settings().mtu;
  out.streams = l.streams();
  send(l, out);
  Link* lp = &l;
  shard_.attach_ws(*s, l.make_pipe(), [this, lp](const proto::Message& m) { send(*lp, m); }, resumed,
                   l.can_use_quic());
  const core::capsule::AssignedAddress addr{0, core::capsule::IpAddress::v4(s->ip), 32};
  s->tunnel->send_address_assign(std::span(&addr, 1));
  s->tunnel->send_routes(shard_.routes_for(*s));
  if (shard_.settings().ways) {
    send(l, *shard_.settings().ways);
  }
  if (auto rc = shard_.catalog_announcement()) {
    send(l, *rc);
  }
}

void Logins::control(Link& l, proto::Message& msg) {
  if (auto* p = std::get_if<proto::Ping>(&msg)) {
    send(l, proto::Pong{p->id, p->padding});
  } else if (auto* sw = std::get_if<proto::SwitchTransport>(&msg); sw != nullptr && sw->to == proto::switch_to_ws) {
    shard_.transport_event(*l.session, core::transport::TransportEvent::peer_to_ws);
  } else if (auto* cr = std::get_if<proto::CatalogRequest>(&msg)) {
    if (auto cat = shard_.catalog_for(cr->version)) {
      send(l, *cat);
    }
  } else if (auto* rs = std::get_if<proto::RouteSelect>(&msg)) {
    shard_.select(*l.session, rs->services);
  }
}

void Logins::on_binary(Link& l, std::span<const std::uint8_t> data) {
  if (l.state != ConnState::tunnel || l.session == nullptr) {
    shard_.count_login(false);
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
  shard_.detach_ws(s);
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
  shard_.detach_ws(*l.session);
  l.session = nullptr;
}

}
