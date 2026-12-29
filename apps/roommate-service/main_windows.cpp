

#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "core/io/loop.hpp"
#include "daemon.hpp"
#include "pipe_name.hpp"
#include "system.hpp"

// After our own headers: these make `interface` a word of the language.
#include <winsock2.h>

#include <windows.h>

#include <sddl.h>
#include <shlobj.h>

namespace {

using roommate::core::Loop;
using roommate::service::Daemon;

wchar_t service_name[] = L"Roommate";
constexpr const wchar_t* display_name = L"Roommate VPN";
constexpr const wchar_t* description = L"Connects this computer to a Roommate VPN server.";
// The system and administrators only, also for what is made inside.
constexpr const wchar_t* data_access = L"O:SYG:SYD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
constexpr DWORD stop_patience = 20000;  // ms

struct CloseService {
  void operator()(SC_HANDLE h) const { ::CloseServiceHandle(h); }
};
using ServiceHandle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, CloseService>;

std::filesystem::path own_path() {
  std::wstring path(32768, L'\0');
  path.resize(::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  return path;
}

// Beside the program, where only an administrator can make folders.
std::filesystem::path data_folder() { return own_path().parent_path() / L"Data"; }

// Makes the folder for the profile, which holds the user's secret.
bool make_private_folder(const std::filesystem::path& folder) {
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(data_access, SDDL_REVISION_1,
                                                              &attributes.lpSecurityDescriptor, nullptr)) {
    return false;
  }
  const bool ok = ::CreateDirectoryW(folder.c_str(), &attributes) || ::GetLastError() == ERROR_ALREADY_EXISTS;
  ::LocalFree(attributes.lpSecurityDescriptor);
  return ok;
}

// ---- Running

// The loop of the service while it runs. Stopping it from another thread is allowed.
Loop* running = nullptr;
SERVICE_STATUS_HANDLE status_handle = nullptr;

void tell_system(DWORD state, DWORD exit_code = NO_ERROR) {
  SERVICE_STATUS status{};
  status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  status.dwCurrentState = state;
  status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
  status.dwWin32ExitCode = exit_code;
  status.dwWaitHint = state == SERVICE_STOP_PENDING ? stop_patience : 3000;
  ::SetServiceStatus(status_handle, &status);
}

// Works until the loop is stopped. `ready` is called when the app can connect.
template <typename Ready>
int work(const std::filesystem::path& pipe, const std::filesystem::path& data, Ready ready) {
  auto loop = Loop::create();
  if (!loop || !make_private_folder(data)) {
    std::fprintf(stderr, "error: the service could not start\n");
    return 1;
  }
  const auto daemon =
      Daemon::start(**loop, {.socket = pipe, .network_state = data / L"state", .profile = data / L"profile.json"});
  if (!daemon) {
    std::fprintf(stderr, "error: %s\n", daemon.error().c_str());
    return 1;
  }
  running = loop->get();
  ready();
  (*loop)->run();
  return 0;
}

DWORD WINAPI on_control(DWORD control, DWORD, void*, void*) {
  switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      tell_system(SERVICE_STOP_PENDING);
      running->stop();
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

void WINAPI service_main(DWORD, wchar_t**) {
  status_handle = ::RegisterServiceCtrlHandlerExW(service_name, on_control, nullptr);
  if (status_handle == nullptr) {
    return;
  }
  tell_system(SERVICE_START_PENDING);
  const int result = work(roommate::service::pipe_name, data_folder(), [] { tell_system(SERVICE_RUNNING); });
  tell_system(SERVICE_STOPPED, result == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR);
}

BOOL WINAPI on_console(DWORD) {
  running->stop();
  return TRUE;
}

// ---- What the installer calls

int failed(const char* what) {
  std::fprintf(stderr, "error: %s (%lu)\n", what, ::GetLastError());
  return 1;
}

// The service has every right, so its folder must be one where only an administrator can put files.
bool in_program_files() {
  wchar_t* folder = nullptr;
  const bool known = ::SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &folder) == S_OK;
  std::error_code ec;
  const bool inside = known && std::filesystem::equivalent(own_path().parent_path().parent_path(), folder, ec) && !ec;
  ::CoTaskMemFree(folder);
  return inside;
}

int install() {
  if (!in_program_files()) {
    std::fputs("error: Roommate has to be in a folder in Program Files\n", stderr);
    return 1;
  }
  const ServiceHandle manager(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE));
  if (!manager) {
    return failed("no access to the system's services");
  }
  const auto command = L'"' + own_path().wstring() + L'"';
  // After the DNS service, whose rules it changes.
  ServiceHandle service(::CreateServiceW(manager.get(), service_name, display_name, SERVICE_ALL_ACCESS,
                                         SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                         command.c_str(), nullptr, nullptr, L"Dnscache\0", nullptr, nullptr));
  if (!service && ::GetLastError() == ERROR_SERVICE_EXISTS) {
    service.reset(::OpenServiceW(manager.get(), service_name, SERVICE_ALL_ACCESS));
  }
  if (!service) {
    return failed("the service could not be added");
  }
  std::wstring text = description;
  SERVICE_DESCRIPTIONW about{text.data()};
  ::ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_DESCRIPTION, &about);
  SC_ACTION again{SC_ACTION_RESTART, 2000};
  SERVICE_FAILURE_ACTIONSW after_crash{};
  after_crash.dwResetPeriod = 60;
  after_crash.cActions = 1;
  after_crash.lpsaActions = &again;
  ::ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_FAILURE_ACTIONS, &after_crash);
  if (!::StartServiceW(service.get(), 0, nullptr) && ::GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
    return failed("the service does not start");
  }
  return 0;
}

// Before an update as well: a program that runs cannot be replaced.
int stop() {
  const ServiceHandle manager(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
  const ServiceHandle service(manager ? ::OpenServiceW(manager.get(), service_name, SERVICE_STOP | SERVICE_QUERY_STATUS)
                                      : nullptr);
  if (!service) {
    return ::GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? 0 : failed("no access to the service");
  }
  SERVICE_STATUS status{};
  ::ControlService(service.get(), SERVICE_CONTROL_STOP, &status);
  for (DWORD waited = 0; waited < stop_patience; waited += 100) {
    if (::QueryServiceStatus(service.get(), &status) && status.dwCurrentState == SERVICE_STOPPED) {
      return 0;
    }
    ::Sleep(100);
  }
  return failed("the service does not stop");
}

int uninstall() {
  const int stopped = stop();
  roommate::service::undo_network_changes({});
  const ServiceHandle manager(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
  const ServiceHandle service(manager ? ::OpenServiceW(manager.get(), service_name, DELETE) : nullptr);
  if (service && !::DeleteService(service.get())) {
    return failed("the service could not be removed");
  }
  std::error_code ec;
  std::filesystem::remove_all(data_folder(), ec);
  return stopped;
}

// ---- What the app starts as an administrator

// Only what a ticket is made of goes into the request.
bool is_ticket(std::wstring_view text) {
  return text.size() == 32 && text.find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

int confirm(const std::filesystem::path& pipe, std::wstring_view ticket) {
  if (!is_ticket(ticket)) {
    return 2;
  }
  const std::string request =
      R"({"id":1,"request":"confirm","ticket":")" + std::string(ticket.begin(), ticket.end()) + "\"}\n";
  const HANDLE file = ::CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return failed("the service does not answer");
  }
  DWORD done = 0;
  std::string answer(512, '\0');
  const bool ok = ::WriteFile(file, request.data(), static_cast<DWORD>(request.size()), &done, nullptr) &&
                  ::ReadFile(file, answer.data(), static_cast<DWORD>(answer.size()), &done, nullptr);
  ::CloseHandle(file);
  answer.resize(done);
  return ok && answer.find("\"ok\":true") != std::string::npos ? 0 : 1;
}

int usage() {
  std::fputs(
      "usage: roommate-service install | stop | uninstall\n"
      "       roommate-service confirm TICKET [PIPE]\n"
      "       roommate-service run PIPE FOLDER    without the system's service manager, for tests\n"
      "Without arguments Windows starts it as a service.\n",
      stderr);
  return 2;
}

}

int wmain(int argc, wchar_t** argv) {
  const std::wstring_view command = argc > 1 ? argv[1] : L"";
  if (argc == 1) {
    const SERVICE_TABLE_ENTRYW table[] = {{service_name, service_main}, {nullptr, nullptr}};
    return ::StartServiceCtrlDispatcherW(table) ? 0 : usage();
  }
  if (command == L"install" && argc == 2) {
    return install();
  }
  if (command == L"stop" && argc == 2) {
    return stop();
  }
  if (command == L"uninstall" && argc == 2) {
    return uninstall();
  }
  if (command == L"confirm" && (argc == 3 || argc == 4)) {
    return confirm(argc == 4 ? std::filesystem::path(argv[3]) : roommate::service::pipe_name, argv[2]);
  }
  if (command == L"run" && argc == 4) {
    ::SetConsoleCtrlHandler(on_console, TRUE);
    return work(argv[2], argv[3], [] {});
  }
  return usage();
}
