#include "manager/manager.hpp"

#include <ctime>

#include "admin/words.hpp"
#include "manager/keys.hpp"
#include "manager/manager_core.hpp"
#include "manager/requests/access_requests.hpp"
#include "manager/requests/new_server.hpp"
#include "manager/requests/server_requests.hpp"
#include "manager/requests/setting_requests.hpp"
#include "manager/requests/user_requests.hpp"

namespace roommate::manager {

namespace {

std::string today() {
  const auto t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[16];
  std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
  return buf;
}

std::string error_json(std::string message) { return "{\"error\":" + to_json(usage(std::move(message))) + "}"; }

}

// Gives each request to the class for its topic.
struct Manager::Impl {
  Impl(std::filesystem::path data_dir, std::string device_name, Host host)
      : core(std::move(data_dir), std::move(device_name), std::move(host)) {}
  // The jobs end while the classes they use are still there.
  ~Impl() { core.workers().finish(); }

  std::string query(const AppRequest& q);
  std::string device_key_line(bool limited);
  void send(const AppRequest& q);
  void on_server(const AppRequest& q, const ServerRecord& r);

  ManagerCore core;
  NewServer new_server{core};
  ServerRequests servers{core};
  UserRequests users{core};
  SettingRequests settings{core};
  AccessRequests access{core};
};

std::string Manager::Impl::query(const AppRequest& q) {
  if (q.what == "servers.list") {
    return core.servers().json();
  }
  if (q.what == "device_key.line") {
    return device_key_line(q.limited);
  }
  if (q.what == "user_name.check") {
    const auto name = q.name.value_or("");
    return to_json(
        NameCheck{admin::valid_user_name(name), std::string(admin::user_name_rule), admin::user_name_from(name)});
  }
  if (q.what == "device.suggested_name") {
    return to_json(NameOut{admin::user_name_from(core.device_name())});
  }
  return error_json("unknown query " + q.what);
}

std::string Manager::Impl::device_key_line(bool limited) {
  const auto point = core.host().device_key ? core.host().device_key() : std::nullopt;
  if (!point) {
    return error_json("this device has no key for servers");
  }
  const auto blob = p256_blob(*point);
  const auto line = public_line(blob, app_key_comment(core.device_name(), today()));
  return to_json(KeyLineOut{limited ? limited_line(line) : line, fingerprint_of_blob(blob)});
}

void Manager::Impl::send(const AppRequest& q) {
  if (q.what == "servers.add") {
    return new_server.add(q);
  }
  if (q.what == "servers.trust") {
    return new_server.trust(q);
  }
  if (q.what == "servers.cancel") {
    return new_server.cancel(q);
  }
  if (q.what == "servers.refresh") {
    return servers.refresh(q);
  }
  if (q.what == "users.add") {
    return users.add_to_several(q);
  }
  const auto r = core.servers().find(q.server);
  if (!r) {
    return core.answers().error(q.id, usage("no server " + q.server));
  }
  if (servers.handle_now(q, *r)) {
    return;
  }
  core.workers().post(q.server, [this, q] {
    // It may have changed, or gone, while the job waited.
    if (const auto now = core.servers().find(q.server)) {
      on_server(q, *now);
    } else {
      core.answers().error(q.id, usage("no server " + q.server));
    }
  });
}

void Manager::Impl::on_server(const AppRequest& q, const ServerRecord& r) {
  if (!servers.handle(q, r) && !users.handle(q, r) && !settings.handle(q, r) && !access.handle(q, r)) {
    core.answers().error(q.id, usage("unknown request " + q.what));
  }
}

Manager::Manager(std::filesystem::path data_dir, std::string device_name, Host host)
    : impl_(std::make_unique<Impl>(std::move(data_dir), std::move(device_name), std::move(host))) {}

Manager::~Manager() = default;

std::string Manager::query(std::string_view request) {
  AppRequest q;
  if (glz::read<lenient>(q, request)) {
    return error_json("not a request");
  }
  return impl_->query(q);
}

void Manager::send(std::string_view request) {
  AppRequest q;
  if (glz::read<lenient>(q, request)) {
    return impl_->core.answers().error(q.id, usage("not a request"));
  }
  impl_->send(q);
}

}
