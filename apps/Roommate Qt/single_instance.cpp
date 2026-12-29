#include "single_instance.hpp"

#include <QLocalSocket>
#include <QStandardPaths>

namespace {

QString nameForUser() {
#ifdef Q_OS_WIN
  // Pipes of all users have their names in one place.
  return "roommate-app-" + qEnvironmentVariable("USERDOMAIN") + '-' + qEnvironmentVariable("USERNAME");
#else
  return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/roommate-app.sock";
#endif
}

constexpr int maxLink = 64 * 1024;
constexpr int patience = 1000;  // ms

}

SingleInstance::SingleInstance(QObject* parent)
    : QObject(parent), name_(nameForUser()) {
  server_.setSocketOptions(QLocalServer::UserAccessOption);
  connect(&server_, &QLocalServer::newConnection, this, &SingleInstance::take);
}

bool SingleInstance::start(const QString& link) {
  QLocalSocket other;
  other.connectToServer(name_);
  if (other.waitForConnected(patience)) {
    other.write(link.toUtf8() + '\n');
    other.waitForBytesWritten(patience);
    other.disconnectFromServer();
    return false;
  }
  // What is there was left by one that crashed.
  QLocalServer::removeServer(name_);
  server_.listen(name_);
  return true;
}

void SingleInstance::take() {
  while (auto* socket = server_.nextPendingConnection()) {
    connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
    const auto read = [this, socket] {
      if (socket->canReadLine()) {
        emit started(QString::fromUtf8(socket->readLine(maxLink)).trimmed());
        socket->disconnectFromServer();
      } else if (socket->bytesAvailable() > maxLink) {
        socket->abort();
      }
    };
    connect(socket, &QLocalSocket::readyRead, this, read);
    read();
  }
}
