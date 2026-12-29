#pragma once

#include <QLocalSocket>
#include <QString>

// How the app reaches the service: a socket on Linux, a named pipe on Windows. service_socket_linux.cpp and
// service_socket_windows.cpp have the two versions.

QString defaultServiceSocket();

// Connects, or starts to. False when the service is not there.
bool openServiceSocket(QLocalSocket& socket, const QString& name);

enum class Consent { given, refused };

// Windows: asks for an administrator, who then confirms the request that the ticket stands for. Waits for the answer.
// On Linux the service asks by itself.
Consent askAdministrator(const QString& ticket, const QString& socketName);
