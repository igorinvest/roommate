#include "service_list.hpp"

#include <QJsonObject>

#include <algorithm>
#include <utility>

void ServiceList::setServices(const QJsonArray& services) {
  std::vector<Service> next;
  next.reserve(static_cast<std::size_t>(services.size()));
  for (const auto& value : services) {
    const auto s = value.toObject();
    next.push_back({s["id"].toString(), s["name"].toString(), s["on"].toBool()});
  }
  const bool same_services =
      std::equal(services_.begin(), services_.end(), next.begin(), next.end(),
                 [](const Service& a, const Service& b) { return a.id == b.id && a.name == b.name; });
  if (same_services && (!onlyOn_ || std::equal(services_.begin(), services_.end(), next.begin(),
                                               [](const Service& a, const Service& b) { return a.on == b.on; }))) {
    // Only switches moved: the list keeps its place on the screen.
    services_ = std::move(next);
    if (!shown_.empty()) {
      emit dataChanged(index(0), index(shown() - 1), {OnRole});
    }
  } else {
    services_ = std::move(next);
    show();
  }
  emit servicesChanged();
  emit shownChanged();
}

void ServiceList::setSearch(const QString& search) {
  if (search_ != search) {
    search_ = search;
    show();
    emit filterChanged();
    emit shownChanged();
  }
}

void ServiceList::setOnlyOn(bool onlyOn) {
  if (onlyOn_ != onlyOn) {
    onlyOn_ = onlyOn;
    show();
    emit filterChanged();
    emit shownChanged();
  }
}

std::vector<std::size_t> ServiceList::matching() const {
  std::vector<std::size_t> out;
  const auto words = search_.trimmed();
  for (std::size_t i = 0; i < services_.size(); ++i) {
    if ((!onlyOn_ || services_[i].on) && services_[i].name.contains(words, Qt::CaseInsensitive)) {
      out.push_back(i);
    }
  }
  return out;
}

void ServiceList::show() {
  beginResetModel();
  shown_ = matching();
  endResetModel();
}

int ServiceList::totalOn() const {
  return static_cast<int>(std::count_if(services_.begin(), services_.end(), [](const Service& s) { return s.on; }));
}

bool ServiceList::othersOn() const {
  const auto shown_on = std::count_if(shown_.begin(), shown_.end(), [this](std::size_t i) { return services_[i].on; });
  return totalOn() > shown_on;
}

QStringList ServiceList::shownIds() const {
  QStringList out;
  for (const auto i : shown_) {
    out += services_[i].id;
  }
  return out;
}

int ServiceList::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : shown(); }

QVariant ServiceList::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() >= shown()) {
    return {};
  }
  const auto& s = services_[shown_[static_cast<std::size_t>(index.row())]];
  switch (role) {
    case IdRole:
      return s.id;
    case Qt::DisplayRole:
    case NameRole:
      return s.name;
    case OnRole:
      return s.on;
    default:
      return {};
  }
}

QHash<int, QByteArray> ServiceList::roleNames() const {
  return {{IdRole, "serviceId"}, {NameRole, "name"}, {OnRole, "on"}};
}
