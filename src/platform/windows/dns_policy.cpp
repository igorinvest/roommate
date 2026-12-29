#include "platform/windows/dns_policy.hpp"

#include <winsock2.h>

#include <windows.h>

#include <cstring>
#include <string>

namespace roommate::platform::win {

namespace {

constexpr const wchar_t* local_rules = L"SYSTEM\\CurrentControlSet\\Services\\Dnscache\\Parameters\\DnsPolicyConfig";
// Where an organisation's rules are. If there are any, Windows does not look at the local ones.
constexpr const wchar_t* policy_rules = L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\DNSClient\\DnsPolicyConfig";
constexpr const wchar_t* rule_name = L"{5E0B1C6D-3A47-4F19-A2C8-71D94E6FB025}";
constexpr DWORD generic_dns_servers = 8;

// Whether another program or an organisation has rules there.
bool has_rules(const wchar_t* where) {
  HKEY key = nullptr;
  if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, where, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
    return false;
  }
  bool found = false;
  wchar_t name[256];
  for (DWORD i = 0; !found; ++i) {
    DWORD size = 256;
    if (::RegEnumKeyExW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
      break;
    }
    found = std::wstring(name, size) != rule_name;
  }
  ::RegCloseKey(key);
  return found;
}

bool set_value(HKEY key, const wchar_t* name, DWORD type, const void* data, std::size_t bytes) {
  return ::RegSetValueExW(key, name, 0, type, static_cast<const BYTE*>(data), static_cast<DWORD>(bytes)) ==
         ERROR_SUCCESS;
}

bool write_rule(const wchar_t* where, const std::wstring& servers) {
  HKEY key = nullptr;
  const auto path = std::wstring(where) + L'\\' + rule_name;
  if (::RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_WRITE | KEY_WOW64_64KEY, nullptr, &key, nullptr) != ERROR_SUCCESS) {
    return false;
  }
  constexpr DWORD version = 1;
  // All names. A list of texts ends with an empty one.
  constexpr wchar_t names[] = L".\0";
  const bool ok =
      set_value(key, L"Version", REG_DWORD, &version, sizeof(version)) &&
      set_value(key, L"Name", REG_MULTI_SZ, names, sizeof(names)) &&
      set_value(key, L"GenericDNSServers", REG_SZ, servers.c_str(), (servers.size() + 1) * sizeof(wchar_t)) &&
      set_value(key, L"ConfigOptions", REG_DWORD, &generic_dns_servers, sizeof(generic_dns_servers));
  ::RegCloseKey(key);
  return ok;
}

bool delete_rule(const wchar_t* where) {
  const auto path = std::wstring(where) + L'\\' + rule_name;
  return ::RegDeleteKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), KEY_WOW64_64KEY, 0) == ERROR_SUCCESS;
}

template <typename Function>
void call(const wchar_t* library, const char* name, auto... arguments) {
  const HMODULE loaded = ::LoadLibraryExW(library, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (loaded == nullptr) {
    return;
  }
  if (const auto found = ::GetProcAddress(loaded, name)) {
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(found));
    std::memcpy(&function, &found, sizeof(function));
    (void)function(arguments...);
  }
  ::FreeLibrary(loaded);
}

// Makes the DNS service read its rules now, and forget the answers it has.
void rules_changed(bool policy) {
  if (policy) {
    constexpr DWORD at_once = 1;  // RP_FORCE
    call<BOOL(WINAPI*)(BOOL, DWORD)>(L"userenv.dll", "RefreshPolicyEx", TRUE, at_once);
  }
  if (const SC_HANDLE manager = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
    if (const SC_HANDLE service = ::OpenServiceW(manager, L"Dnscache", SERVICE_PAUSE_CONTINUE)) {
      SERVICE_STATUS status{};
      ::ControlService(service, SERVICE_CONTROL_PARAMCHANGE, &status);
      ::CloseServiceHandle(service);
    }
    ::CloseServiceHandle(manager);
  }
  call<BOOL(WINAPI*)()>(L"dnsapi.dll", "DnsFlushResolverCache");
}

}

bool set_dns_rule(const std::vector<core::Ipv4>& servers) {
  std::wstring list;
  for (const auto& s : servers) {
    const auto text = s.str();
    list += (list.empty() ? L"" : L"; ") + std::wstring(text.begin(), text.end());
  }
  const bool policy = has_rules(policy_rules);
  const bool ok = write_rule(local_rules, list) && (!policy || write_rule(policy_rules, list));
  rules_changed(policy);
  return ok;
}

void remove_dns_rule() {
  const bool local = delete_rule(local_rules);
  const bool policy = delete_rule(policy_rules);
  if (local || policy) {
    rules_changed(policy);
  }
}

}
