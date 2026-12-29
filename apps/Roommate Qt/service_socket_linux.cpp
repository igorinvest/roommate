#include "service_socket.hpp"

QString defaultServiceSocket() { return "/run/roommate/service.sock"; }

bool openServiceSocket(QLocalSocket& socket, const QString& name) {
  socket.connectToServer(name);
  return true;
}

Consent askAdministrator(const QString&, const QString&) { return Consent::refused; }
