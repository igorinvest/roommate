#include "manager/manager.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

#include "keys.hpp"
#include "messages.hpp"
#include "worker.hpp"
#include "admin/words.hpp"
#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "roommated.hpp"

namespace roommate::manager {

namespace {

constexpr glz::opts lenient{.null_terminated = false, .error_on_unknown_keys = false};
constexpr auto connect_timeout = std::chrono::seconds(15);

template <typename T>
std::string to_json(const T& v) {
  std::string s;
  (void)glz::write_json(v, s);
  return s;
}

std::string new_id() {
  const auto b = core::crypto::random_array<16>();
  char out[37];
  std::snprintf(out, sizeof out, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1],
                b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
  return out;
}

std::string today() {
  const auto t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[16];
  std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
  return buf;
}

ErrorKind fail_kind(Fail f) {
  switch (f) {
    case Fail::server: return ErrorKind::server;
    case Fail::not_installed: return ErrorKind::not_installed;
    case Fail::needs_sudo: return ErrorKind::needs_sudo;
    case Fail::limited_key: return ErrorKind::limited_key;
    case Fail::unreadable: return ErrorKind::unreadable;
    case Fail::connection: return ErrorKind::connection;
  }
  return ErrorKind::unreadable;
}

ErrorOut error_out(const ManagerError& e) { return {fail_kind(e.kind), e.key, e.message}; }

ErrorOut usage(std::string message) { return {ErrorKind::request, "", std::move(message)}; }

std::string applied_warning(const admin::AppliedDoc& a) {
  return a.ok() ? std::string() : "Saved, but the running server did not take it yet: " + a.text;
}

}

// ---------------------------------------------------------------------------------------------------

struct Manager::Impl {
  std::filesystem::path file;
  std::string device_name;
  Host host;

  std::mutex m;
  std::vector<ServerRecord> records;
  std::map<std::string, ServerView> views;
  std::map<std::string, std::shared_ptr<Runner>> sessions;
  struct PendingAdd {
    Target target;
    std::string name;
    KeyRef key;
    std::string key_secret;
    std::shared_ptr<Runner> runner;
    std::string fingerprint;
  };
  std::map<std::string, PendingAdd> pending;
  // Declared last: destroyed first, so running jobs end before the state they use.
  std::map<std::string, std::unique_ptr<Worker>> workers;

  Impl(std::filesystem::path dir, std::string device, Host h)
      : file(std::move(dir) / "servers.json"), device_name(std::move(device)), host(std::move(h)) {
    if (!host.connect) {
      host.connect = [](const Target& t, const Credentials& c, const std::string& pinned,
                        std::chrono::seconds timeout) -> std::expected<SshConnection, SshError> {
        auto s = SshSession::open(t, c, pinned, timeout);
        if (!s) {
          return std::unexpected(s.error());
        }
        auto fp = (*s)->fingerprint();
        return SshConnection{std::move(*s), std::move(fp)};
      };
    }
    std::ifstream in(file);
    std::stringstream text;
    text << in.rdbuf();
    Book book;
    if (!text.str().empty() && !glz::read<lenient>(book, text.str())) {
      records = std::move(book.servers);
    }
    for (const auto& r : records) {
      views[r.id] = view_of(r, ServerView{});
    }
  }

  ~Impl() {
    // Workers first (they use everything else), while the rest is still there.
    std::map<std::string, std::unique_ptr<Worker>> w;
    {
      std::lock_guard l(m);
      w.swap(workers);
    }
    w.clear();
  }

  // --- small helpers ------------------------------------------------------------------------------

  void emit(const std::string& json) {
    if (host.event) {
      host.event(json);
    }
  }

  void reply(std::uint64_t id, const std::string& result_json) {
    emit("{\"id\":" + std::to_string(id) + ",\"result\":" + result_json + "}");
  }

  void reply_error(std::uint64_t id, const ErrorOut& e) {
    emit("{\"id\":" + std::to_string(id) + ",\"error\":" + to_json(e) + "}");
  }

  void post(const std::string& queue, std::function<void()> job) {
    Worker* w = nullptr;
    {
      std::lock_guard l(m);
      auto& slot = workers[queue];
      if (!slot) {
        slot = std::make_unique<Worker>();
      }
      w = slot.get();
    }
    w->post(std::move(job));
  }

  // Caller holds m.
  void save_locked() {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const auto tmp = file.string() + ".new";
    {
      std::ofstream out(tmp, std::ios::trunc);
      out << to_json(Book{records});
    }
    std::filesystem::rename(tmp, file, ec);
  }

  std::optional<ServerRecord> record(const std::string& id) {
    std::lock_guard l(m);
    for (const auto& r : records) {
      if (r.id == id) {
        return r;
      }
    }
    return std::nullopt;
  }

  void update_record(const ServerRecord& r) {
    std::lock_guard l(m);
    for (auto& x : records) {
      if (x.id == r.id) {
        x = r;
      }
    }
    views[r.id] = view_of(r, views[r.id]);
    save_locked();
  }

  // Caller holds m.
  std::string servers_json_locked() {
    ServersEvent e;
    for (const auto& r : records) {
      e.servers.push_back(views[r.id]);
    }
    return to_json(e);
  }

  void announce() {
    std::string json;
    {
      std::lock_guard l(m);
      json = servers_json_locked();
    }
    emit(json);
  }

  // --- what is shown ------------------------------------------------------------------------------

  static std::string link_address(const ServerRecord& r, const std::optional<admin::StatusDoc>& s) {
    if (!r.client_address.empty()) {
      return r.client_address;
    }
    // A WebSocket server with its own domain puts that into links itself.
    if (s && !s->reality && s->websocket && !s->websocket->domain.empty()) {
      return {};
    }
    return r.host;
  }

  ServerView view_of(const ServerRecord& r, ServerView v) const {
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
    return v;
  }

  static void apply_status(ServerView& v, const admin::StatusDoc& s) {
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

  static void apply_error(ServerView& v, const ManagerError& e) {
    v.message = e.message;
    switch (e.kind) {
      case Fail::not_installed: v.state = ServerState::not_installed; break;
      case Fail::needs_sudo: v.state = ServerState::needs_sudo; break;
      default: v.state = ServerState::unreachable; break;
    }
    v.status.reset();
  }

  void set_state(const ServerRecord& r, const std::function<void(ServerView&)>& change) {
    {
      std::lock_guard l(m);
      auto& v = views[r.id];
      change(v);
      v = view_of(r, v);
    }
    announce();
  }

  // --- connections --------------------------------------------------------------------------------

  std::expected<Credentials, ManagerError> credentials(const KeyRef& key, const std::string& key_secret = {}) {
    Credentials c;
    if (key.kind == KeySource::device) {
      auto point = host.device_key ? host.device_key() : std::nullopt;
      if (!point) {
        return std::unexpected(ManagerError{Fail::connection, "", "this device has no key for servers"});
      }
      c.public_blob = p256_blob(*point);
      auto sign = host.device_sign;
      c.sign = [sign](std::string_view data) -> std::optional<std::string> {
        auto der = sign ? sign(data) : std::nullopt;
        if (!der) {
          return std::nullopt;
        }
        return ssh_ecdsa_signature(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(der->data()), der->size()));
      };
      return c;
    }
    std::string secret = key_secret;
    if (secret.empty()) {
      auto stored = host.secret_get ? host.secret_get("keyfile:" + key.id) : std::nullopt;
      if (!stored) {
        return std::unexpected(ManagerError{Fail::connection, "",
                                     "the key file for this server is no longer on this device; remove the "
                                     "server and add it again"});
      }
      secret = *stored;
    }
    KeySpec spec;
    (void)glz::read<lenient>(spec, secret);
    c.key_file = spec.text;
    c.passphrase = spec.passphrase;
    return c;
  }

  // The server's connection, opened (and its host key checked) if there is none. On its worker only.
  std::expected<std::shared_ptr<Runner>, ManagerError> session(const ServerRecord& r) {
    {
      std::lock_guard l(m);
      if (auto it = sessions.find(r.id); it != sessions.end() && it->second->alive()) {
        return it->second;
      }
      sessions.erase(r.id);
    }
    auto creds = credentials(r.key);
    if (!creds) {
      return std::unexpected(creds.error());
    }
    auto c = host.connect(Target{r.host, r.port, r.user}, *creds, r.host_key, connect_timeout);
    if (!c) {
      return std::unexpected(from_ssh(c.error()));
    }
    std::shared_ptr<Runner> runner = std::move(c->runner);
    std::lock_guard l(m);
    sessions[r.id] = runner;
    return runner;
  }

  // The server's connection for one request. A kept connection may have died unnoticed; a command that
  // never started on it is run again on a new one, once. A command that started is never repeated.
  class Kept final : public Runner {
   public:
    Kept(Impl& impl, const ServerRecord& r, std::shared_ptr<Runner> runner)
        : impl_(impl), r_(r), runner_(std::move(runner)) {}
    using Runner::run;
    std::expected<Output, SshError> run(const std::string& command, std::string_view input,
                                        std::chrono::seconds limit) override {
      auto out = runner_->run(command, input, limit);
      if (out || out.error().kind != SshFail::not_started || reopened_) {
        return out;
      }
      reopened_ = true;
      {
        std::lock_guard l(impl_.m);
        impl_.sessions.erase(r_.id);
      }
      auto s = impl_.session(r_);
      if (!s) {
        return std::unexpected(SshError{s.error().ssh, s.error().message});
      }
      runner_ = std::move(*s);
      return runner_->run(command, input, limit);
    }
    bool alive() const override { return runner_->alive(); }

   private:
    Impl& impl_;
    const ServerRecord& r_;
    std::shared_ptr<Runner> runner_;
    bool reopened_ = false;
  };

  // Runs `body` with the server's roommated; a failed connection marks the server unreachable.
  template <typename T>
  Got<T> with(const ServerRecord& r, const std::function<Got<T>(Roommated&)>& body) {
    auto s = session(r);
    if (!s) {
      set_state(r, [&](ServerView& v) { apply_error(v, s.error()); });
      return std::unexpected(s.error());
    }
    Kept kept(*this, r, std::move(*s));
    Roommated rm(kept, r.access == Access::sudo);
    auto out = body(rm);
    if (!out && out.error().kind == Fail::connection) {
      {
        std::lock_guard l(m);
        sessions.erase(r.id);
      }
      set_state(r, [&](ServerView& v) { apply_error(v, out.error()); });
    }
    return out;
  }

  // --- requests -----------------------------------------------------------------------------------

  std::string query(const AppRequest& q) {
    if (q.what == "servers.list") {
      std::lock_guard l(m);
      return servers_json_locked();
    }
    if (q.what == "device_key.line") {
      auto point = host.device_key ? host.device_key() : std::nullopt;
      if (!point) {
        return "{\"error\":" + to_json(usage("this device has no key for servers")) + "}";
      }
      const auto blob = p256_blob(*point);
      auto line = public_line(blob, app_key_comment(device_name, today()));
      return to_json(KeyLineOut{q.limited ? limited_line(line) : line, fingerprint_of_blob(blob)});
    }
    if (q.what == "user_name.check") {
      const auto name = q.name.value_or("");
      return to_json(NameCheck{admin::valid_user_name(name), std::string(admin::user_name_rule),
                               admin::user_name_from(name)});
    }
    if (q.what == "device.suggested_name") {
      return to_json(NameOut{admin::user_name_from(device_name)});
    }
    return "{\"error\":" + to_json(usage("unknown query " + q.what)) + "}";
  }

  void send(AppRequest q) {
    const auto& w = q.what;
    if (w == "servers.add") return add(q);
    if (w == "servers.trust") return trust(q);
    if (w == "servers.cancel") return cancel(q);
    if (w == "servers.refresh") return refresh_request(q);
    auto r = record(q.server);
    if (w != "users.add" && !r) {
      return reply_error(q.id, usage("no server " + q.server));
    }
    if (w == "servers.update") return update(q, *r);
    if (w == "servers.remove") return remove(q, *r);
    if (w == "servers.move") return move(q, *r);
    if (w == "users.add") return add_user_to_several(q);
    // The rest run on the server's own queue.
    post(r->id, [this, q, id = r->id] {
      auto rec = record(id);
      if (!rec) {
        return reply_error(q.id, usage("no server " + id));
      }
      on_server(q, *rec);
    });
  }

  void on_server(const AppRequest& q, const ServerRecord& r) {
    const auto& w = q.what;
    if (w == "servers.selftest") {
      return answer<admin::SelftestDoc>(q, r, [](Roommated& rm) { return rm.selftest(); });
    }
    if (w == "servers.recheck_sudo") return recheck_sudo(q, r);
    if (w == "servers.restart") return restart(q, r);
    if (w == "users.pause" || w == "users.resume" || w == "users.remove") return change_user(q, r);
    if (w == "users.link") {
      const auto name = q.name.value_or("");
      const auto address = current_link_address(r);
      return answer<admin::UserProfileDoc>(q, r, [&](Roommated& rm) { return rm.link(name, address); });
    }
    if (w == "device.connect") return connect_device(q, r);
    if (w == "settings.list") return settings_list(q, r);
    if (w == "settings.set" || w == "settings.unset" || w == "settings.certificate") return settings_change(q, r);
    if (w == "catalog.list") {
      return answer<admin::CatalogDoc>(q, r, [](Roommated& rm) { return rm.catalog(); });
    }
    if (w == "catalog.refresh") {
      return answer<admin::RefreshDoc>(q, r, [](Roommated& rm) { return rm.refresh_catalog(); });
    }
    if (w == "access.list") return access_list(q, r);
    if (w == "access.remove") return access_remove(q, r);
    reply_error(q.id, usage("unknown request " + w));
  }

  template <typename T>
  void answer(const AppRequest& q, const ServerRecord& r, const std::function<Got<T>(Roommated&)>& body) {
    auto out = with<T>(r, body);
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    reply(q.id, to_json(*out));
  }

  std::string current_link_address(const ServerRecord& r) {
    std::lock_guard l(m);
    return link_address(r, views[r.id].status);
  }

  // --- adding a server ----------------------------------------------------------------------------

  void add(const AppRequest& q) {
    const auto id = new_id();
    post("pending:" + id, [this, q, id] {
      PendingAdd p;
      p.target = Target{core::trim(q.host).empty() ? std::string() : std::string(core::trim(q.host)), q.port,
                        q.user.empty() ? std::string("root") : q.user};
      if (p.target.host.empty() || p.target.port == 0) {
        return reply_error(q.id, usage("give the server's address and SSH port"));
      }
      p.name = q.name && !core::trim(*q.name).empty() ? std::string(core::trim(*q.name)) : p.target.host;
      const auto spec = q.key.value_or(KeySpec{KeySource::device, "", "", ""});
      if (spec.kind == KeySource::file) {
        if (spec.text.find("PRIVATE KEY-----") == std::string::npos) {
          return reply_error(q.id, {ErrorKind::key, "", "this is not a private key file (OpenSSH or PEM)"});
        }
        p.key = KeyRef{KeySource::file, new_id(), spec.label.empty() ? std::string("key file") : spec.label};
        p.key_secret = to_json(KeySpec{KeySource::file, spec.text, spec.passphrase, spec.label});
      } else {
        p.key = KeyRef{KeySource::device, "", ""};
      }
      auto creds = credentials(p.key, p.key_secret);
      if (!creds) {
        return reply_error(q.id, error_out(creds.error()));
      }
      auto c = host.connect(p.target, *creds, "", connect_timeout);
      if (!c) {
        auto e = error_out(from_ssh(c.error()));
        if (c.error().kind == SshFail::refused) {
          e.kind = ErrorKind::refused;
          e.message = p.key.kind == KeySource::device
                          ? "The server did not accept this device's key. Add its line to ~/.ssh/authorized_keys "
                            "of " + p.target.user + " and try again."
                          : "The server did not accept this key for " + p.target.user + ".";
        } else if (c.error().kind == SshFail::bad_key) {
          e.kind = ErrorKind::bad_key;
        }
        return reply_error(q.id, e);
      }
      p.runner = std::move(c->runner);
      p.fingerprint = c->fingerprint;
      {
        std::lock_guard l(m);
        pending[id] = p;
      }
      reply(q.id, to_json(Pending{id, p.fingerprint}));
    });
  }

  void cancel(const AppRequest& q) {
    std::lock_guard l(m);
    pending.erase(q.pending);
    reply(q.id, to_json(Done{}));
  }

  void trust(const AppRequest& q) {
    post("pending:" + q.pending, [this, q] {
      PendingAdd p;
      {
        std::lock_guard l(m);
        auto it = pending.find(q.pending);
        if (it == pending.end()) {
          return reply_error(q.id, usage("nothing to trust; add the server again"));
        }
        p = it->second;
        pending.erase(it);
      }
      ServerRecord r;
      r.id = new_id();
      r.name = p.name;
      r.host = p.target.host;
      r.port = p.target.port;
      r.user = p.target.user;
      r.key = p.key;
      r.host_key = p.fingerprint;
      ServerView v;
      Roommated probe(*p.runner, false);
      auto uid = probe.uid();
      if (!uid) {
        return reply_error(q.id, error_out(uid.error()));
      }
      if (*uid != 0) {
        auto sudo = probe.check_sudo();
        if (!sudo) {
          return reply_error(q.id, error_out(sudo.error()));
        }
        r.access = *sudo == Roommated::Sudo::refused ? Access::needs_sudo : Access::sudo;
        if (*sudo == Roommated::Sudo::not_installed) {
          apply_error(v, ManagerError{Fail::not_installed, "", "Roommate is not installed on this server"});
        }
      }
      if (r.access != Access::needs_sudo && v.state == ServerState::checking) {
        Roommated rm(*p.runner, r.access == Access::sudo);
        if (auto st = rm.status()) {
          apply_status(v, *st);
        } else {
          apply_error(v, st.error());
        }
      }
      if (!p.key_secret.empty() && host.secret_put && !host.secret_put("keyfile:" + p.key.id, p.key_secret)) {
        return reply_error(q.id, usage("the key file could not be kept in this device's keychain"));
      }
      {
        std::lock_guard l(m);
        records.push_back(r);
        views[r.id] = view_of(r, v);
        sessions[r.id] = p.runner;
        save_locked();
      }
      ServerView out;
      {
        std::lock_guard l(m);
        out = views[r.id];
      }
      reply(q.id, to_json(out));
      announce();
    });
  }

  void update(const AppRequest& q, ServerRecord r) {
    if (q.name) {
      const auto n = core::trim(*q.name);
      if (n.empty()) {
        return reply_error(q.id, usage("a server needs a name"));
      }
      r.name = std::string(n);
    }
    if (q.label) r.label = std::string(core::trim(*q.label));
    if (q.address) r.client_address = std::string(core::trim(*q.address));
    update_record(r);
    reply(q.id, to_json(Done{}));
    announce();
  }

  void remove(const AppRequest& q, const ServerRecord& r) {
    {
      std::lock_guard l(m);
      records.erase(std::remove_if(records.begin(), records.end(), [&](const ServerRecord& x) { return x.id == r.id; }),
                    records.end());
      views.erase(r.id);
      sessions.erase(r.id);
      save_locked();
    }
    if (r.key.kind == KeySource::file && host.secret_delete) {
      host.secret_delete("keyfile:" + r.key.id);
    }
    reply(q.id, to_json(Done{}));
    announce();
  }

  void move(const AppRequest& q, const ServerRecord& r) {
    {
      std::lock_guard l(m);
      auto it = std::find_if(records.begin(), records.end(), [&](const ServerRecord& x) { return x.id == r.id; });
      if (it != records.end()) {
        auto moved = *it;
        records.erase(it);
        const auto to = std::clamp<std::size_t>(static_cast<std::size_t>(std::max(q.to, 0)), 0, records.size());
        records.insert(records.begin() + static_cast<std::ptrdiff_t>(to), moved);
        save_locked();
      }
    }
    reply(q.id, to_json(Done{}));
    announce();
  }

  // --- state --------------------------------------------------------------------------------------

  void refresh_request(const AppRequest& q) {
    std::vector<ServerRecord> list;
    if (q.server.empty()) {
      std::lock_guard l(m);
      list = records;
    } else if (auto r = record(q.server)) {
      list.push_back(*r);
    }
    for (const auto& r : list) {
      post(r.id, [this, id = r.id] {
        if (auto rec = record(id)) {
          refresh(*rec);
        }
      });
    }
    reply(q.id, to_json(Done{}));
  }

  void refresh(const ServerRecord& r) {
    if (r.access == Access::needs_sudo) {
      return set_state(r, [](ServerView&) {});
    }
    set_state(r, [](ServerView& v) {
      if (v.state == ServerState::unreachable) {
        v.state = ServerState::checking;
      }
    });
    auto st = with<admin::StatusDoc>(r, [](Roommated& rm) { return rm.status(); });
    set_state(r, [&](ServerView& v) {
      if (st) {
        apply_status(v, *st);
      } else {
        apply_error(v, st.error());
      }
    });
  }

  void recheck_sudo(const AppRequest& q, ServerRecord r) {
    auto s = session(r);
    if (!s) {
      return reply_error(q.id, error_out(s.error()));
    }
    Roommated probe(**s, false);
    auto sudo = probe.check_sudo();
    if (!sudo) {
      return reply_error(q.id, error_out(sudo.error()));
    }
    if (*sudo == Roommated::Sudo::refused) {
      return reply_error(q.id, {ErrorKind::needs_sudo, "",
                                "sudo still asks for a password. Check the line in /etc/sudoers.d/roommated."});
    }
    r.access = Access::sudo;
    update_record(r);
    set_state(r, [](ServerView& v) { v.state = ServerState::checking; });
    refresh(r);
    reply(q.id, to_json(Done{}));
  }

  void restart(const AppRequest& q, const ServerRecord& r) {
    auto out = with<int>(r, [](Roommated& rm) -> Got<int> {
      auto done = rm.restart();
      if (!done) {
        return std::unexpected(done.error());
      }
      return 0;
    });
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    refresh(r);
    reply(q.id, to_json(Done{}));
  }

  // --- users --------------------------------------------------------------------------------------

  void change_user(const AppRequest& q, const ServerRecord& r) {
    const auto name = q.name.value_or("");
    auto out = with<admin::UserChangedDoc>(r, [&](Roommated& rm) -> Got<admin::UserChangedDoc> {
      if (q.what == "users.remove") return rm.remove_user(name);
      return rm.set_enabled(name, q.what == "users.resume");
    });
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    reply(q.id, to_json(UserChange{out->change, out->applied, applied_warning(out->applied)}));
    refresh(r);
  }

  void add_user_to_several(const AppRequest& q) {
    const auto name = q.name.value_or("");
    if (!admin::valid_user_name(name)) {
      return reply_error(q.id, {ErrorKind::server, "name", "a user name is " + std::string(admin::user_name_rule)});
    }
    auto targets = q.servers;
    if (targets.empty() && !q.server.empty()) {
      targets.push_back(q.server);
    }
    if (targets.empty()) {
      return reply_error(q.id, usage("choose at least one server"));
    }
    struct Gather {
      std::mutex m;
      AddResults results;
      std::size_t left = 0;
    };
    auto g = std::make_shared<Gather>();
    g->left = targets.size();
    for (const auto& id : targets) {
      post(id, [this, q, id, name, g] {
        AddResult res;
        res.server = id;
        if (auto r = record(id)) {
          res.server_name = r->name;
          const auto address = current_link_address(*r);
          auto out = with<admin::UserAddedDoc>(*r, [&](Roommated& rm) { return rm.add_user(name, address); });
          if (out) {
            res.ok = true;
            res.link = out->link;
            res.warning = applied_warning(out->applied);
          } else {
            res.error = out.error().message;
          }
          refresh(*r);
        } else {
          res.error = "no such server";
        }
        bool last = false;
        AddResults all;
        {
          std::lock_guard l(g->m);
          g->results.results.push_back(res);
          last = --g->left == 0;
          if (last) {
            all = g->results;
          }
        }
        if (last) {
          reply(q.id, to_json(all));
        }
      });
    }
  }

  void connect_device(const AppRequest& q, const ServerRecord& r) {
    const auto name = q.name && !q.name->empty() ? *q.name : admin::user_name_from(device_name);
    if (!admin::valid_user_name(name)) {
      return reply_error(q.id, {ErrorKind::server, "name", "a user name is " + std::string(admin::user_name_rule)});
    }
    const auto address = current_link_address(r);
    auto out = with<Connected>(r, [&](Roommated& rm) -> Got<Connected> {
      auto list = rm.users();
      if (!list) {
        return std::unexpected(list.error());
      }
      const bool exists = std::any_of(list->users.begin(), list->users.end(),
                                      [&](const admin::UserDoc& u) { return u.name == name; });
      if (exists) {
        auto p = rm.link(name, address);
        if (!p) {
          return std::unexpected(p.error());
        }
        return Connected{name, p->link, false};
      }
      auto a = rm.add_user(name, address);
      if (!a) {
        return std::unexpected(a.error());
      }
      return Connected{name, a->link, true};
    });
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    reply(q.id, to_json(*out));
    refresh(r);
  }

  // --- settings -----------------------------------------------------------------------------------

  void settings_list(const AppRequest& q, const ServerRecord& r) {
    auto out = with<SettingRows>(r, [](Roommated& rm) -> Got<SettingRows> {
      auto all = rm.settings();
      if (!all) {
        return std::unexpected(all.error());
      }
      SettingRows rows;
      rows.certificate = all->certificate;
      rows.website = all->website;
      for (const auto& s : all->settings) {
        rows.settings.push_back({s.key, s.kind, s.help, s.fallback, s.set,
                        s.set && s.value ? value_text(*s.value) : std::string(), "", s.label, s.pane, s.explain,
                        s.choices, s.unit, s.links});
      }
      return rows;
    });
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    reply(q.id, to_json(*out));
  }

  void settings_change(const AppRequest& q, const ServerRecord& r) {
    auto out = with<SettingChanged>(r, [&](Roommated& rm) -> Got<SettingChanged> {
      const auto changes = q.changes.empty() ? std::map<std::string, std::string>{{q.setting, q.value}} : q.changes;
      auto s = q.what == "settings.set"           ? rm.set(changes)
               : q.what == "settings.certificate" ? rm.import_certificate(q.value)
                                                  : rm.unset(q.setting);
      if (!s) {
        return std::unexpected(s.error());
      }
      SettingChanged c;
      c.set = s->set;
      c.text = s->set && s->value ? value_text(*s->value) : std::string();
      c.restart_needed = s->restart.value_or(false);
      c.can_restart = true;
      c.restart_command = "sudo roommated restart";
      c.new_links = s->new_links.value_or(false);
      c.users = s->users.value_or(std::vector<std::string>{});
      return c;
    });
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    reply(q.id, to_json(*out));
  }

  // --- access -------------------------------------------------------------------------------------

  std::string own_fingerprint(const ServerRecord& r) {
    if (r.key.kind != KeySource::device || !host.device_key) {
      return {};
    }
    auto point = host.device_key();
    return point ? fingerprint_of_blob(p256_blob(*point)) : std::string();
  }

  void access_list(const AppRequest& q, const ServerRecord& r) {
    auto text = with<std::string>(r, [](Roommated& rm) { return rm.read_authorized_keys(); });
    if (!text && text.error().kind == Fail::limited_key) {
      return reply(q.id, to_json(AccessView{true, {}, 0}));
    }
    if (!text) {
      return reply_error(q.id, error_out(text.error()));
    }
    const auto own = own_fingerprint(r);
    AccessView a;
    for (const auto& line : parse_authorized_keys(*text)) {
      if (line.blob.empty()) {
        continue;
      }
      if (!line.is_app()) {
        ++a.others;
        continue;
      }
      auto device = line.comment.substr(app_label.size());
      while (!device.empty() && device.front() == ' ') {
        device.erase(0, 1);
      }
      const auto fp = fingerprint_of_blob(line.blob);
      a.keys.push_back({fp, device, line.is_limited(), fp == own});
    }
    reply(q.id, to_json(a));
  }

  void access_remove(const AppRequest& q, const ServerRecord& r) {
    if (q.fingerprint.empty() || q.fingerprint == own_fingerprint(r)) {
      return reply_error(q.id, usage("this device's own key cannot be removed from here"));
    }
    auto out = with<int>(r, [&](Roommated& rm) -> Got<int> {
      // Read again just before writing, so a line added meanwhile is kept.
      auto text = rm.read_authorized_keys();
      if (!text) {
        return std::unexpected(text.error());
      }
      auto lines = parse_authorized_keys(*text);
      const auto before = lines.size();
      lines.erase(std::remove_if(lines.begin(), lines.end(),
                                 [&](const KeyLine& l) { return !l.blob.empty() && fingerprint_of_blob(l.blob) == q.fingerprint; }),
                  lines.end());
      if (lines.size() == before) {
        return std::unexpected(ManagerError{Fail::server, "", "that key is no longer there"});
      }
      auto done = rm.write_authorized_keys(render_authorized_keys(lines));
      if (!done) {
        return std::unexpected(done.error());
      }
      return 0;
    });
    if (!out) {
      return reply_error(q.id, error_out(out.error()));
    }
    reply(q.id, to_json(Done{}));
  }
};

// ---------------------------------------------------------------------------------------------------

Manager::Manager(std::filesystem::path data_dir, std::string device_name, Host host)
    : impl_(std::make_unique<Impl>(std::move(data_dir), std::move(device_name), std::move(host))) {}

Manager::~Manager() = default;

std::string Manager::query(std::string_view request) {
  AppRequest q;
  if (glz::read<lenient>(q, request)) {
    return "{\"error\":" + to_json(usage("not a request")) + "}";
  }
  return impl_->query(q);
}

void Manager::send(std::string_view request) {
  AppRequest q;
  if (glz::read<lenient>(q, request)) {
    return impl_->reply_error(q.id, usage("not a request"));
  }
  impl_->send(std::move(q));
}

}
