#include "manager/requests/setting_requests.hpp"

#include "manager/requests/requests.hpp"

namespace roommate::manager {

namespace {

SettingRows rows_of(const admin::SettingListDoc& doc) {
  SettingRows rows;
  rows.certificate = doc.certificate;
  rows.website = doc.website;
  for (const auto& s : doc.settings) {
    rows.settings.push_back({.key = s.key,
                             .kind = s.kind,
                             .help = s.help,
                             .fallback = s.fallback,
                             .set = s.set,
                             .text = s.set && s.value ? value_text(*s.value) : std::string(),
                             .error = "",
                             .label = s.label,
                             .pane = s.pane,
                             .explain = s.explain,
                             .choices = s.choices,
                             .unit = s.unit,
                             .links = s.links});
  }
  return rows;
}

SettingChanged changed_of(const admin::SettingDoc& doc) {
  SettingChanged c;
  c.set = doc.set;
  c.text = doc.set && doc.value ? value_text(*doc.value) : std::string();
  c.restart_needed = doc.restart.value_or(false);
  c.can_restart = true;
  c.restart_command = "sudo roommated restart";
  c.new_links = doc.new_links.value_or(false);
  c.users = doc.users.value_or(std::vector<std::string>{});
  return c;
}

}

bool SettingRequests::handle(const AppRequest& q, const ServerRecord& r) {
  static const ServerHandlers<SettingRequests> handlers{
      {"settings.list", &SettingRequests::list},      {"settings.set", &SettingRequests::set},
      {"settings.unset", &SettingRequests::unset},    {"settings.certificate", &SettingRequests::import_certificate},
      {"catalog.list", &SettingRequests::catalog},    {"catalog.refresh", &SettingRequests::refresh_catalog},
      {"catalog.add", &SettingRequests::add_service}, {"catalog.remove", &SettingRequests::remove_service},
  };
  return dispatch(*this, handlers, q, r);
}

void SettingRequests::list(const AppRequest& q, const ServerRecord& r) {
  const auto doc = core_.with<admin::SettingListDoc>(r, [](Roommated& rm) { return rm.settings(); });
  core_.answers().reply(q.id, doc.transform(rows_of));
}

void SettingRequests::set(const AppRequest& q, const ServerRecord& r) {
  const auto changes = q.changes.empty() ? std::map<std::string, std::string>{{q.setting, q.value}} : q.changes;
  change(q, r, [&](Roommated& rm) { return rm.set(changes); });
}

void SettingRequests::unset(const AppRequest& q, const ServerRecord& r) {
  change(q, r, [&](Roommated& rm) { return rm.unset(q.setting); });
}

void SettingRequests::import_certificate(const AppRequest& q, const ServerRecord& r) {
  change(q, r, [&](Roommated& rm) { return rm.import_certificate(q.value); });
}

void SettingRequests::change(const AppRequest& q, const ServerRecord& r, const Change& body) {
  core_.answers().reply(q.id, core_.with<admin::SettingDoc>(r, body).transform(changed_of));
}

void SettingRequests::catalog(const AppRequest& q, const ServerRecord& r) {
  core_.answers().reply(q.id, core_.with<admin::CatalogDoc>(r, [](Roommated& rm) { return rm.catalog(); }));
}

void SettingRequests::add_service(const AppRequest& q, const ServerRecord& r) {
  const auto out = core_.with<admin::ServiceAddedDoc>(
      r, [&](Roommated& rm) { return rm.add_service(q.name.value_or(""), q.value, q.list); });
  if (!out) {
    return core_.answers().error(q.id, error_out(out.error()));
  }
  core_.answers().reply(q.id, ServiceAdded{out->service, warning(out->applied)});
  core_.refresh(r);
}

void SettingRequests::remove_service(const AppRequest& q, const ServerRecord& r) {
  const auto out = core_.with<admin::ServiceRemovedDoc>(r, [&](Roommated& rm) { return rm.remove_service(q.service); });
  if (!out) {
    return core_.answers().error(q.id, error_out(out.error()));
  }
  core_.answers().reply(q.id, ServiceRemoved{out->id, warning(out->applied)});
  core_.refresh(r);
}

void SettingRequests::refresh_catalog(const AppRequest& q, const ServerRecord& r) {
  core_.answers().reply(q.id, core_.with<admin::RefreshDoc>(r, [](Roommated& rm) { return rm.refresh_catalog(); }));
}

}
