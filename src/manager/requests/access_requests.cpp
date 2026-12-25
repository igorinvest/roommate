#include "manager/requests/access_requests.hpp"

#include "manager/keys.hpp"
#include "manager/requests/requests.hpp"

namespace roommate::manager {

namespace {

std::string device_of(const KeyLine& line) {
  const auto name = line.comment.substr(app_label.size());
  const auto start = name.find_first_not_of(' ');
  return start == std::string::npos ? std::string() : name.substr(start);
}

AccessView view_of(const std::string& authorized_keys, const std::string& own) {
  AccessView view;
  for (const auto& line : parse_authorized_keys(authorized_keys)) {
    if (line.blob.empty()) {
      continue;
    }
    if (!line.is_app()) {
      ++view.others;
      continue;
    }
    const auto fingerprint = fingerprint_of_blob(line.blob);
    view.keys.push_back({fingerprint, device_of(line), line.is_limited(), fingerprint == own});
  }
  return view;
}

}

bool AccessRequests::handle(const AppRequest& q, const ServerRecord& r) {
  static const ServerHandlers<AccessRequests> handlers{
      {"access.list", &AccessRequests::list},
      {"access.remove", &AccessRequests::remove},
  };
  return dispatch(*this, handlers, q, r);
}

std::string AccessRequests::own_fingerprint(const ServerRecord& r) const {
  const auto& device_key = core_.host().device_key;
  if (r.key.kind != KeySource::device || !device_key) {
    return {};
  }
  const auto point = device_key();
  return point ? fingerprint_of_blob(p256_blob(*point)) : std::string();
}

void AccessRequests::list(const AppRequest& q, const ServerRecord& r) {
  const auto text = core_.with<std::string>(r, [](Roommated& rm) { return rm.read_authorized_keys(); });
  if (!text && text.error().kind == Fail::limited_key) {
    return core_.answers().reply(q.id, AccessView{.limited = true, .keys = {}, .others = 0});
  }
  core_.answers().reply(q.id, text.transform([&](const auto& t) { return view_of(t, own_fingerprint(r)); }));
}

void AccessRequests::remove(const AppRequest& q, const ServerRecord& r) {
  if (q.fingerprint.empty() || q.fingerprint == own_fingerprint(r)) {
    return core_.answers().error(q.id, usage("this device's own key cannot be removed from here"));
  }
  core_.answers().reply(q.id, core_.with<void>(r, [&](Roommated& rm) -> Got<void> {
    // Read again just before writing, so a line added meanwhile is kept.
    const auto text = rm.read_authorized_keys();
    if (!text) {
      return std::unexpected(text.error());
    }
    auto lines = parse_authorized_keys(*text);
    const auto removed = std::erase_if(
        lines, [&](const KeyLine& l) { return !l.blob.empty() && fingerprint_of_blob(l.blob) == q.fingerprint; });
    if (removed == 0) {
      return std::unexpected(ManagerError{Fail::server, "", "that key is no longer there"});
    }
    return rm.write_authorized_keys(render_authorized_keys(lines));
  }));
}

}
