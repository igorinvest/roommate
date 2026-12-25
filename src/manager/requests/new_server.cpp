#include "manager/requests/new_server.hpp"

#include <cstdio>

#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "manager/server_view.hpp"

namespace roommate::manager {

namespace {

std::string new_id() {
  const auto b = core::crypto::random_array<16>();
  char out[37];
  std::snprintf(out, sizeof out, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1],
                b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
  return out;
}

std::string or_else(std::string text, std::string fallback) { return text.empty() ? fallback : text; }

std::string worker_name(const std::string& id) { return "pending:" + id; }

ErrorOut connect_error(const SshError& error, const Target& target, KeySource key) {
  auto e = error_out(from_ssh(error));
  if (error.kind == SshFail::refused) {
    e.kind = ErrorKind::refused;
    e.message = key == KeySource::device
                    ? "The server did not accept this device's key. Add its line to ~/.ssh/authorized_keys of " +
                          target.user + " and try again."
                    : "The server did not accept this key for " + target.user + ".";
  } else if (error.kind == SshFail::bad_key) {
    e.kind = ErrorKind::bad_key;
  }
  return e;
}

// How the login may run roommated, and what the server said about itself.
struct FirstLook {
  Access access = Access::root;
  ServerView view;
};

Got<FirstLook> first_look(Runner& runner) {
  FirstLook look;
  Roommated plain(runner, false);
  const auto uid = plain.uid();
  if (!uid) {
    return std::unexpected(uid.error());
  }
  if (*uid != 0) {
    const auto sudo = plain.check_sudo();
    if (!sudo) {
      return std::unexpected(sudo.error());
    }
    look.access = *sudo == Roommated::Sudo::refused ? Access::needs_sudo : Access::sudo;
    if (*sudo == Roommated::Sudo::not_installed) {
      show_error(look.view, ManagerError{Fail::not_installed, "", "Roommate is not installed on this server"});
      return look;
    }
  }
  if (look.access != Access::needs_sudo) {
    show(look.view, Roommated(runner, look.access == Access::sudo).status());
  }
  return look;
}

}

void NewServer::add(const AppRequest& q) {
  const auto id = new_id();
  core_.workers().post(worker_name(id), [this, q, id] { connect(q, id); });
}

void NewServer::connect(const AppRequest& q, const std::string& id) {
  const auto& answers = core_.answers();
  Waiting w;
  w.target = Target{std::string(core::trim(q.host)), q.port, or_else(q.user, "root")};
  if (w.target.host.empty() || w.target.port == 0) {
    return answers.error(q.id, usage("give the server's address and SSH port"));
  }
  w.name = or_else(std::string(core::trim(q.name.value_or(""))), w.target.host);
  if (q.key && q.key->kind == KeySource::file) {
    if (q.key->text.find("PRIVATE KEY-----") == std::string::npos) {
      return answers.error(q.id, {ErrorKind::key, "", "this is not a private key file (OpenSSH or PEM)"});
    }
    w.key = KeyRef{KeySource::file, new_id(), or_else(q.key->label, "key file")};
    w.key_secret = to_json(*q.key);
  }
  const auto credentials = core_.connections().credentials(w.key, w.key_secret);
  if (!credentials) {
    return answers.error(q.id, error_out(credentials.error()));
  }
  auto opened = core_.connections().open(w.target, *credentials, "");
  if (!opened) {
    return answers.error(q.id, connect_error(opened.error(), w.target, w.key.kind));
  }
  w.runner = std::move(opened->runner);
  w.fingerprint = opened->fingerprint;
  {
    std::lock_guard lock(mutex_);
    waiting_[id] = w;
  }
  answers.reply(q.id, Pending{id, w.fingerprint});
}

void NewServer::cancel(const AppRequest& q) {
  (void)take(q.pending);
  core_.answers().done(q.id);
}

void NewServer::trust(const AppRequest& q) {
  core_.workers().post(worker_name(q.pending), [this, q] {
    if (const auto w = take(q.pending)) {
      accept(q, *w);
    } else {
      core_.answers().error(q.id, usage("nothing to trust; add the server again"));
    }
  });
}

std::optional<NewServer::Waiting> NewServer::take(const std::string& id) {
  std::lock_guard lock(mutex_);
  auto node = waiting_.extract(id);
  return node ? std::optional(std::move(node.mapped())) : std::nullopt;
}

void NewServer::accept(const AppRequest& q, const Waiting& w) {
  const auto& answers = core_.answers();
  const auto look = first_look(*w.runner);
  if (!look) {
    return answers.error(q.id, error_out(look.error()));
  }
  ServerRecord r;
  r.id = new_id();
  r.name = w.name;
  r.host = w.target.host;
  r.port = w.target.port;
  r.user = w.target.user;
  r.key = w.key;
  r.host_key = w.fingerprint;
  r.access = look->access;
  const auto& keep_secret = core_.host().secret_put;
  if (!w.key_secret.empty() && keep_secret && !keep_secret(key_file_secret(w.key.id), w.key_secret)) {
    return answers.error(q.id, usage("the key file could not be kept in this device's keychain"));
  }
  core_.connections().keep(r.id, w.runner);
  answers.reply(q.id, core_.servers().add(r, look->view));
  core_.announce();
}

}
