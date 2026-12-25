#include "manager/requests/user_requests.hpp"

#include <algorithm>
#include <memory>
#include <mutex>

#include "admin/words.hpp"
#include "manager/requests/requests.hpp"

namespace roommate::manager {

namespace {

ErrorOut bad_name() { return {ErrorKind::server, "name", "a user name is " + std::string(admin::user_name_rule)}; }

std::string warning(const admin::AppliedDoc& a) {
  return a.ok() ? std::string() : "Saved, but the running server did not take it yet: " + a.text;
}

// Collects the results of several threads.
class Gather {
public:
  explicit Gather(std::size_t expected) : left_(expected) {}

  // Returns all of them when this is the last one.
  std::optional<AddResults> add(AddResult r) {
    std::lock_guard lock(mutex_);
    all_.results.push_back(std::move(r));
    return --left_ == 0 ? std::optional(all_) : std::nullopt;
  }

private:
  std::mutex mutex_;
  AddResults all_;
  std::size_t left_;
};

}

bool UserRequests::handle(const AppRequest& q, const ServerRecord& r) {
  static const ServerHandlers<UserRequests> handlers{
      {"users.pause", &UserRequests::change},
      {"users.resume", &UserRequests::change},
      {"users.remove", &UserRequests::change},
      {"users.link", &UserRequests::link},
      {"device.connect", &UserRequests::connect_device},
  };
  return dispatch(*this, handlers, q, r);
}

void UserRequests::change(const AppRequest& q, const ServerRecord& r) {
  const auto name = q.name.value_or("");
  const auto out = core_.with<admin::UserChangedDoc>(r, [&](Roommated& rm) {
    return q.what == "users.remove" ? rm.remove_user(name) : rm.set_enabled(name, q.what == "users.resume");
  });
  if (!out) {
    return core_.answers().error(q.id, error_out(out.error()));
  }
  core_.answers().reply(q.id, UserChange{out->change, out->applied, warning(out->applied)});
  core_.refresh(r);
}

void UserRequests::link(const AppRequest& q, const ServerRecord& r) {
  const auto address = core_.servers().link_address(r.id);
  core_.answers().reply(
      q.id, core_.with<admin::UserProfileDoc>(r, [&](Roommated& rm) { return rm.link(q.name.value_or(""), address); }));
}

void UserRequests::add_to_several(const AppRequest& q) {
  const auto name = q.name.value_or("");
  if (!admin::valid_user_name(name)) {
    return core_.answers().error(q.id, bad_name());
  }
  auto targets = q.servers;
  if (targets.empty() && !q.server.empty()) {
    targets.push_back(q.server);
  }
  if (targets.empty()) {
    return core_.answers().error(q.id, usage("choose at least one server"));
  }
  const auto gather = std::make_shared<Gather>(targets.size());
  for (const auto& server : targets) {
    core_.workers().post(server, [this, id = q.id, server, name, gather] {
      if (const auto all = gather->add(add(server, name))) {
        core_.answers().reply(id, *all);
      }
    });
  }
}

AddResult UserRequests::add(const std::string& server, const std::string& name) {
  AddResult result;
  result.server = server;
  const auto r = core_.servers().find(server);
  if (!r) {
    result.error = "no such server";
    return result;
  }
  result.server_name = r->name;
  const auto address = core_.servers().link_address(server);
  const auto out = core_.with<admin::UserAddedDoc>(*r, [&](Roommated& rm) { return rm.add_user(name, address); });
  if (out) {
    result.ok = true;
    result.link = out->link;
    result.warning = warning(out->applied);
  } else {
    result.error = out.error().message;
  }
  core_.refresh(*r);
  return result;
}

void UserRequests::connect_device(const AppRequest& q, const ServerRecord& r) {
  const auto name = q.name && !q.name->empty() ? *q.name : admin::user_name_from(core_.device_name());
  if (!admin::valid_user_name(name)) {
    return core_.answers().error(q.id, bad_name());
  }
  const auto address = core_.servers().link_address(r.id);
  const auto out = core_.with<Connected>(r, [&](Roommated& rm) -> Got<Connected> {
    const auto list = rm.users();
    if (!list) {
      return std::unexpected(list.error());
    }
    const bool exists =
        std::any_of(list->users.begin(), list->users.end(), [&](const auto& u) { return u.name == name; });
    if (exists) {
      return rm.link(name, address).transform([&](const auto& doc) { return Connected{name, doc.link, false}; });
    }
    return rm.add_user(name, address).transform([&](const auto& doc) { return Connected{name, doc.link, true}; });
  });
  core_.answers().reply(q.id, out);
  if (out) {
    core_.refresh(r);
  }
}

}
