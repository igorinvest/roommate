#pragma once

#include <QtQmlIntegration/qqmlintegration.h>
#include <QAbstractListModel>
#include <QJsonArray>
#include <QString>
#include <QStringList>

#include <vector>

// The services the server offers, as a list for the screen: those that match the search, thousands if need be.
class ServiceList : public QAbstractListModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("It belongs to VpnService")

  Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY filterChanged)
  // Shows only the services that are on.
  Q_PROPERTY(bool onlyOn READ onlyOn WRITE setOnlyOn NOTIFY filterChanged)
  Q_PROPERTY(int total READ total NOTIFY servicesChanged)
  Q_PROPERTY(int totalOn READ totalOn NOTIFY servicesChanged)
  Q_PROPERTY(int shown READ shown NOTIFY shownChanged)
  // Whether some service that is not shown is on: only then can all that are shown be turned off.
  Q_PROPERTY(bool othersOn READ othersOn NOTIFY shownChanged)

public:
  enum Role { IdRole = Qt::UserRole + 1, NameRole, OnRole };

  using QAbstractListModel::QAbstractListModel;

  void setServices(const QJsonArray& services);

  const QString& search() const { return search_; }
  void setSearch(const QString& search);
  bool onlyOn() const { return onlyOn_; }
  void setOnlyOn(bool onlyOn);
  int total() const { return static_cast<int>(services_.size()); }
  int totalOn() const;
  int shown() const { return static_cast<int>(shown_.size()); }
  bool othersOn() const;
  Q_INVOKABLE QStringList shownIds() const;

  int rowCount(const QModelIndex& parent = {}) const override;
  QVariant data(const QModelIndex& index, int role) const override;
  QHash<int, QByteArray> roleNames() const override;

signals:
  void filterChanged();
  void servicesChanged();
  void shownChanged();

private:
  struct Service {
    QString id;
    QString name;
    bool on = false;
  };

  std::vector<std::size_t> matching() const;
  void show();

  std::vector<Service> services_;
  // Places in services_.
  std::vector<std::size_t> shown_;
  QString search_;
  bool onlyOn_ = false;
};
