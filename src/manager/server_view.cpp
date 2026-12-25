#include "manager/server_view.hpp"

namespace roommate::manager {

namespace {

std::string link_address(const ServerRecord& r, const std::optional<admin::StatusDoc>& s) {
  if (!r.client_address.empty()) {
    return r.client_address;
  }
  // A WebSocket server with its own domain puts that into links itself.
  if (s && !s->reality && s->websocket && !s->websocket->domain.empty()) {
    return {};
  }
  return r.host;
}

}

void show_record(ServerView& v, const ServerRecord& r) {
  v.id = r.id;
  v.name = r.name;
  v.label = r.label;
  v.host = r.host;
  v.port = r.port;
  v.user = r.user;
  v.key = r.key.kind == KeySource::device ? "This device's key" : "Key file " + r.key.label;
  v.fingerprint = r.host_key;
  v.access = r.access;
  v.client_address = r.client_address;
  v.sudoers_line = r.user + " ALL=(root) NOPASSWD: /usr/sbin/roommated";
  if (r.access == Access::needs_sudo) {
    v.state = ServerState::needs_sudo;
    v.message = "The login is not root, and sudo asks for a password.";
  }
  v.link_address = link_address(r, v.status);
  v.ready = v.state == ServerState::running || v.state == ServerState::stopped;
}

void show_status(ServerView& v, const admin::StatusDoc& s) {
  v.status = s;
  v.message.clear();
  v.connected_now = 0;
  v.month = {};
  v.users = static_cast<unsigned>(s.users.size());
  for (const auto& u : s.users) {
    v.connected_now += u.connected > 0 ? 1U : 0U;
    v.month.up += u.month.up;
    v.month.down += u.month.down;
  }
  if (s.error) {
    v.state = ServerState::broken;
    v.message = s.error->message;
  } else if (!s.configured) {
    v.state = ServerState::not_set_up;
  } else {
    v.state = s.running ? ServerState::running : ServerState::stopped;
  }
}

void show_error(ServerView& v, const ManagerError& e) {
  v.message = e.message;
  switch (e.kind) {
    case Fail::not_installed:
      v.state = ServerState::not_installed;
      break;
    case Fail::needs_sudo:
      v.state = ServerState::needs_sudo;
      break;
    default:
      v.state = ServerState::unreachable;
      break;
  }
  v.status.reset();
}

void show(ServerView& v, const Got<admin::StatusDoc>& s) {
  if (s) {
    show_status(v, *s);
  } else {
    show_error(v, s.error());
  }
}

}
