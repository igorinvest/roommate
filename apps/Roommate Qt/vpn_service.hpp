#pragma once

#include <QtQmlIntegration/qqmlintegration.h>
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QLocalSocket>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

#include "service_list.hpp"

// The background service, as the screens see it: its state, and what they can ask it to do. The service decides;
// this only passes on. See apps/roommate-service/protocol.hpp for the messages.
class VpnService : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("There is one, made in main.cpp")

  // no-service, no-profile, disconnected, connecting, connected, reconnecting or disconnecting
  Q_PROPERTY(QString phase READ phase NOTIFY stateChanged)
  // Everything else the service said: the members of `State` in protocol.hpp.
  Q_PROPERTY(QJsonObject state READ state NOTIFY stateChanged)
  Q_PROPERTY(ServiceList* services READ services CONSTANT)
  // Why the service cannot be used at all.
  Q_PROPERTY(QString trouble READ trouble NOTIFY stateChanged)
  // Why the last request was refused; empty after the next one that was not.
  Q_PROPERTY(QString error READ error NOTIFY errorChanged)
  // A profile is being added or removed: the system may be showing its password window.
  Q_PROPERTY(bool changingProfile READ changingProfile NOTIFY changingProfileChanged)
  // From a link the user opened, to be confirmed.
  Q_PROPERTY(QString offeredLink READ offeredLink WRITE setOfferedLink NOTIFY offeredLinkChanged)
  Q_PROPERTY(QStringList log READ log NOTIFY logChanged)

public:
  explicit VpnService(QString socketPath, QObject* parent = nullptr);
  ~VpnService() override;

  QString phase() const;
  // Whether the user has switched the VPN on, even if it is not connected yet.
  bool isOn() const;
  const QJsonObject& state() const { return state_; }
  ServiceList* services() { return &services_; }
  const QString& trouble() const { return trouble_; }
  const QString& error() const { return error_; }
  bool changingProfile() const { return changingProfile_; }
  const QString& offeredLink() const { return offeredLink_; }
  void setOfferedLink(const QString& link);
  const QStringList& log() const { return log_; }

  Q_INVOKABLE void toggle();
  Q_INVOKABLE void connectVpn();
  Q_INVOKABLE void disconnectVpn();
  // An import link, or the text of a configuration file.
  Q_INVOKABLE void importProfile(const QString& text);
  Q_INVOKABLE void importFile(const QUrl& file);
  Q_INVOKABLE void removeServer(const QString& id);
  // The one that the settings and the services are about.
  Q_INVOKABLE void chooseServer(const QString& id);
  Q_INVOKABLE void useServer(const QString& id, bool on);
  // So many places down, or up when negative.
  Q_INVOKABLE void moveServer(const QString& id, int by);
  Q_INVOKABLE void setTakesOver(const QString& id, bool may);
  Q_INVOKABLE void ask(bool again = false);
  // Any of routing, path, way, quic and start_with_computer.
  Q_INVOKABLE void change(const QJsonObject& settings);
  Q_INVOKABLE void select(const QStringList& ids, bool on);
  Q_INVOKABLE void dismissEnded();
  Q_INVOKABLE void dismissError();
  Q_INVOKABLE void readLog();
  // Copies what whoever runs the server needs to help: no secrets from the profile.
  Q_INVOKABLE void copyReport();
  // The state in one or two words.
  Q_INVOKABLE static QString phaseWords(const QString& phase);
  Q_INVOKABLE static QString wayName(const QString& way);

signals:
  void stateChanged();
  void errorChanged();
  void changingProfileChanged();
  void offeredLinkChanged();
  void logChanged();
  void profileAdded();

private:
  using Answer = std::function<void(const QJsonObject&)>;

  void reach();
  void greet();
  // Gets an administrator to agree to the request the service holds back (Windows).
  void confirm(const QString& ticket);
  void lost();
  void readLines();
  void take(const QJsonObject& message);
  void send(const QString& request, QJsonObject with = {}, Answer answer = {});
  void setError(const QString& error);
  void setChangingProfile(bool changing);

  QString socketPath_;
  QLocalSocket socket_;
  QTimer again_;
  QByteArray input_;
  qint64 lastId_ = 0;
  QHash<qint64, Answer> waiting_;

  QJsonObject state_;
  ServiceList services_;
  QString trouble_;
  QString error_;
  bool refused_ = false;
  bool changingProfile_ = false;
  QString offeredLink_;
  QStringList log_;
};
