#include "service_socket.hpp"

#include <QCoreApplication>
#include <QDir>

#include <windows.h>

#include <shellapi.h>

#include "pipe_name.hpp"

QString defaultServiceSocket() { return roommate::service::pipe_name; }

bool openServiceSocket(QLocalSocket& socket, const QString& name) {
  // QLocalSocket would ask for the right to make such a pipe as well, which only the service has.
  constexpr DWORD access =
      FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE;
  const HANDLE pipe = ::CreateFileW(reinterpret_cast<const wchar_t*>(name.utf16()), access, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED, nullptr);
  if (pipe == INVALID_HANDLE_VALUE) {
    return false;
  }
  if (!socket.setSocketDescriptor(reinterpret_cast<qintptr>(pipe))) {
    ::CloseHandle(pipe);
    return false;
  }
  return true;
}

Consent askAdministrator(const QString& ticket, const QString& socketName) {
  const auto program =
      QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/roommate-service.exe").toStdWString();
  const auto arguments = (QStringLiteral("confirm ") + ticket + " \"" + socketName + '"').toStdWString();
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  info.lpVerb = L"runas";  // with the system's question to the user
  info.lpFile = program.c_str();
  info.lpParameters = arguments.c_str();
  info.nShow = SW_HIDE;
  if (!::ShellExecuteExW(&info) || info.hProcess == nullptr) {
    return Consent::refused;
  }
  constexpr DWORD patience = 10000;  // ms
  DWORD result = 1;
  const bool ended = ::WaitForSingleObject(info.hProcess, patience) == WAIT_OBJECT_0 &&
                     ::GetExitCodeProcess(info.hProcess, &result);
  ::CloseHandle(info.hProcess);
  return ended && result == 0 ? Consent::given : Consent::refused;
}
