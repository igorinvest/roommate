#include "manager/requests/server_requests.hpp"

#include <chrono>
#include <thread>

#include "core/base/text.hpp"
#include "manager/requests/requests.hpp"

namespace roommate::manager {

namespace {

// How long roommated needs until its state can be asked for.
constexpr std::chrono::milliseconds restart_time{1500};

}

bool ServerRequests::handle(const AppRequest& q, const ServerRecord& r) {
  static const ServerHandlers<ServerRequests> handlers{
      {"servers.selftest", &ServerRequests::selftest},
      {"servers.recheck_sudo", &ServerRequests::recheck_sudo},
      {"servers.restart", &ServerRequests::restart},
  };
  return dispatch(*this, handlers, q, r);
}

bool ServerRequests::handle_now(const AppRequest& q, const ServerRecord& r) {
  static const ServerHandlers<ServerRequests> handlers{
      {"servers.update", &ServerRequests::update},
      {"servers.remove", &ServerRequests::remove},
      {"servers.move", &ServerRequests::move},
  };
  return dispatch(*this, handlers, q, r);
}

void ServerRequests::refresh(const AppRequest& q) {
  std::vector<ServerRecord> list;
  if (q.server.empty()) {
    list = core_.servers().all();
  } else if (auto r = core_.servers().find(q.server)) {
    list.push_back(*r);
  }
  for (const auto& r : list) {
    core_.workers().post(r.id, [this, id = r.id] {
      if (auto now = core_.servers().find(id)) {
        core_.refresh(*now);
      }
    });
  }
  core_.answers().done(q.id);
}

void ServerRequests::update(const AppRequest& q, const ServerRecord& r) {
  auto changed = r;
  if (q.name) {
    changed.name = std::string(core::trim(*q.name));
    if (changed.name.empty()) {
      return core_.answers().error(q.id, usage("a server needs a name"));
    }
  }
  if (q.label) {
    changed.label = std::string(core::trim(*q.label));
  }
  if (q.address) {
    changed.client_address = std::string(core::trim(*q.address));
  }
  core_.servers().update(changed);
  core_.answers().done(q.id);
  core_.announce();
}

void ServerRequests::remove(const AppRequest& q, const ServerRecord& r) {
  core_.servers().remove(r.id);
  core_.connections().drop(r.id);
  if (r.key.kind == KeySource::file && core_.host().secret_delete) {
    core_.host().secret_delete(key_file_secret(r.key.id));
  }
  core_.answers().done(q.id);
  core_.announce();
}

void ServerRequests::move(const AppRequest& q, const ServerRecord& r) {
  core_.servers().move(r.id, q.to);
  core_.answers().done(q.id);
  core_.announce();
}

void ServerRequests::selftest(const AppRequest& q, const ServerRecord& r) {
  core_.answers().reply(q.id, core_.with<admin::SelftestDoc>(r, [](Roommated& rm) { return rm.selftest(); }));
}

void ServerRequests::recheck_sudo(const AppRequest& q, const ServerRecord& r) {
  const auto runner = core_.connections().get(r);
  if (!runner) {
    return core_.answers().error(q.id, error_out(runner.error()));
  }
  const auto sudo = Roommated(**runner, false).check_sudo();
  if (!sudo) {
    return core_.answers().error(q.id, error_out(sudo.error()));
  }
  if (*sudo == Roommated::Sudo::refused) {
    return core_.answers().error(q.id, {ErrorKind::needs_sudo, "",
                                        "sudo still asks for a password. Check the line in /etc/sudoers.d/roommated."});
  }
  auto changed = r;
  changed.access = Access::sudo;
  core_.servers().update(changed);
  core_.show_change(changed, [](ServerView& v) { v.state = ServerState::checking; });
  core_.refresh(changed);
  core_.answers().done(q.id);
}

void ServerRequests::restart(const AppRequest& q, const ServerRecord& r) {
  const auto restarted = core_.with<void>(r, [](Roommated& rm) { return rm.restart(); });
  if (restarted) {
    std::this_thread::sleep_for(restart_time);
    core_.refresh(r);
  }
  core_.answers().reply(q.id, restarted);
}

}
