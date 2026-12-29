#include "vpn_service.hpp"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QUrl>

#include <utility>

#include "service_socket.hpp"

namespace {

using namespace std::chrono_literals;

// A profile is a few hundred bytes; the service takes 64 KB.
constexpr qint64 maxProfile = 64 * 1024;

QString transportName(const QString& transport) {
  if (transport == "ws") {
    return "WebSocket";
  }
  return transport.toUpper();
}

}

VpnService::VpnService(QString socketPath, QObject* parent) : QObject(parent), socketPath_(std::move(socketPath)) {
  connect(&socket_, &QLocalSocket::connected, this, &VpnService::greet);
  connect(&socket_, &QLocalSocket::readyRead, this, &VpnService::readLines);
  connect(&socket_, &QLocalSocket::disconnected, this, &VpnService::lost);
  connect(&socket_, &QLocalSocket::errorOccurred, this, &VpnService::lost);
  again_.setSingleShot(true);
  connect(&again_, &QTimer::timeout, this, &VpnService::reach);
  reach();
}

VpnService::~VpnService() {
  // It closes as it is destroyed, and says so when the other members are gone.
  socket_.disconnect(this);
}

// ---- The connection to the service

void VpnService::reach() {
  if (socket_.state() == QLocalSocket::UnconnectedState) {
    input_.clear();
    if (!openServiceSocket(socket_, socketPath_)) {
      lost();
    } else if (socket_.state() == QLocalSocket::ConnectedState && waiting_.isEmpty()) {
      greet();  // at once, without the signal
    }
  }
}

void VpnService::greet() {
  send("watch", {}, [this](const QJsonObject& reply) {
    if (!reply["ok"].toBool()) {
      // Not this person's to use. Asking again and again would not change it.
      refused_ = true;
      trouble_ = reply["error"].toString();
      emit stateChanged();
    }
  });
}

void VpnService::confirm(const QString& ticket) {
  if (askAdministrator(ticket, socketPath_) == Consent::given) {
    return;  // the answer to the request follows
  }
  // The service goes on waiting with this connection, so start a new one.
  waiting_.clear();
  setChangingProfile(false);
  setError(tr("This needs an administrator's approval."));
  const QSignalBlocker quiet(socket_);
  socket_.abort();
  again_.start(0ms);
}

void VpnService::lost() {
  waiting_.clear();
  setChangingProfile(false);
  if (!refused_) {
    state_ = {};
    trouble_ = tr("The Roommate service on this computer is not running.");
  }
  emit stateChanged();
  again_.start(2s);
}

void VpnService::readLines() {
  input_ += socket_.readAll();
  qsizetype start = 0;
  for (qsizetype end = 0; (end = input_.indexOf('\n', start)) >= 0; start = end + 1) {
    const auto message = QJsonDocument::fromJson(QByteArrayView(input_).sliced(start, end - start).toByteArray());
    take(message.object());
  }
  input_.remove(0, start);
}

void VpnService::take(const QJsonObject& message) {
  const auto event = message["event"].toString();
  if (event == "state") {
    refused_ = false;
    trouble_.clear();
    state_ = message["state"].toObject();
    emit stateChanged();
  } else if (event == "services") {
    services_.setServices(message["services"].toArray());
  } else if (event == "confirm") {
    // Not from here: it waits for a window of the system, and there may be more lines to read.
    QTimer::singleShot(0, this, [this, ticket = message["ticket"].toString()] { confirm(ticket); });
  } else if (const auto answer = waiting_.take(message["id"].toInteger())) {
    answer(message);
  }
}

void VpnService::send(const QString& request, QJsonObject with, Answer answer) {
  if (socket_.state() != QLocalSocket::ConnectedState) {
    return;
  }
  with["id"] = ++lastId_;
  with["request"] = request;
  if (!answer) {
    answer = [this](const QJsonObject& reply) { setError(reply["ok"].toBool() ? "" : reply["error"].toString()); };
  }
  waiting_.insert(lastId_, std::move(answer));
  socket_.write(QJsonDocument(with).toJson(QJsonDocument::Compact) + '\n');
}

// ---- What the screens show

QString VpnService::phase() const { return trouble_.isEmpty() ? state_["phase"].toString("no-service") : "no-service"; }

bool VpnService::isOn() const {
  const auto p = phase();
  return p == "connected" || p == "connecting" || p == "reconnecting";
}

QString VpnService::phaseWords(const QString& phase) {
  static const QHash<QString, QString> words{
      {"no-service", tr("Not available")},     {"no-profile", tr("No profile")}, {"disconnected", tr("Disconnected")},
      {"connecting", tr("Connecting…")},       {"connected", tr("Connected")},   {"reconnecting", tr("Reconnecting…")},
      {"disconnecting", tr("Disconnecting…")},
  };
  return words.value(phase);
}

QString VpnService::wayName(const QString& way) { return way == "reality" ? "REALITY" : "WebSocket"; }

void VpnService::setError(const QString& error) {
  if (error_ != error) {
    error_ = error;
    emit errorChanged();
  }
}

void VpnService::dismissError() { setError({}); }

void VpnService::setChangingProfile(bool changing) {
  if (changingProfile_ != changing) {
    changingProfile_ = changing;
    emit changingProfileChanged();
  }
}

void VpnService::setOfferedLink(const QString& link) {
  if (offeredLink_ != link) {
    offeredLink_ = link;
    emit offeredLinkChanged();
  }
}

// ---- What the user does

void VpnService::toggle() {
  if (phase() == "disconnected") {
    connectVpn();
  } else if (isOn()) {
    disconnectVpn();
  }
}

void VpnService::connectVpn() { send("connect"); }

void VpnService::disconnectVpn() { send("disconnect"); }

void VpnService::importProfile(const QString& text) {
  if (changingProfile_ || socket_.state() != QLocalSocket::ConnectedState) {
    return;
  }
  setChangingProfile(true);
  send("import", {{"profile", text}}, [this](const QJsonObject& reply) {
    setChangingProfile(false);
    const bool ok = reply["ok"].toBool();
    setError(ok ? "" : reply["error"].toString());
    if (ok) {
      setOfferedLink({});
      emit profileAdded();
    }
  });
}

void VpnService::importFile(const QUrl& url) {
  QFile file(url.toLocalFile());
  if (!file.open(QIODevice::ReadOnly) || file.size() > maxProfile) {
    setError(tr("The file could not be read."));
    return;
  }
  importProfile(QString::fromUtf8(file.read(maxProfile)));
}

void VpnService::removeServer(const QString& id) {
  setChangingProfile(true);
  send("remove_profile", {{"server", id}}, [this](const QJsonObject& reply) {
    setChangingProfile(false);
    setError(reply["ok"].toBool() ? "" : reply["error"].toString());
  });
}

void VpnService::chooseServer(const QString& id) { send("choose", {{"server", id}}); }

void VpnService::useServer(const QString& id, bool on) { send("use", {{"server", id}, {"on", on}}); }

void VpnService::moveServer(const QString& id, int by) { send("arrange", {{"server", id}, {"by", by}}); }

void VpnService::setTakesOver(const QString& id, bool may) { send("arrange", {{"server", id}, {"takes_over", may}}); }

void VpnService::ask(bool again) { send("ask", {{"again", again}}); }

void VpnService::change(const QJsonObject& settings) { send("set", settings); }

void VpnService::select(const QStringList& ids, bool on) {
  if (!ids.isEmpty()) {
    send("select", {{"services", QJsonArray::fromStringList(ids)}, {"on", on}});
  }
}

void VpnService::dismissEnded() { send("dismiss"); }

void VpnService::readLog() {
  send("log", {}, [this](const QJsonObject& reply) {
    QStringList lines;
    for (const auto& line : reply["log"].toArray()) {
      lines += line.toString();
    }
    if (lines != log_) {
      log_ = lines;
      emit logChanged();
    }
  });
}

void VpnService::copyReport() {
  QStringList report{"Roommate", QSysInfo::prettyProductName() + ' ' + QSysInfo::currentCpuArchitecture(),
                     "State: " + phaseWords(phase())};
  const auto add = [&report](const QString& name, const QString& value) {
    if (!value.isEmpty()) {
      report += name + ": " + value;
    }
  };
  const auto servers = state_["servers"].toArray();
  if (servers.size() > 1) {
    for (const auto& s : servers) {
      const auto words = s.toObject()["words"].toString();
      add("Server", !s.toObject()["on"].toBool() ? "off" : words.isEmpty() ? "on" : words);
    }
  } else if (!state_["way"].toString().isEmpty()) {
    add("Way in", wayName(state_["way"].toString()));
    add("Connections travel as", state_["path"].toString());
  }
  add("Connected over", transportName(state_["transport"].toString()));
  add("Problem", state_["problem"].toString());
  add("Turned off", state_["ended"].toString());
  add("Service", trouble_);
  report += "";
  report += log_;
  QGuiApplication::clipboard()->setText(report.join('\n'));
}
