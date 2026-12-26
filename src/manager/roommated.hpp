#pragma once

// roommated's commands run over a Runner (an SSH session), their JSON read into roommate::admin
// types.

#include <expected>
#include <map>
#include <string>
#include <string_view>

#include "admin/json.hpp"
#include "manager/ssh.hpp"

namespace roommate::manager {

enum class Fail {
  // roommated said what was wrong; `key` names the setting or answer when there is one.
  server,
  not_installed,
  // The login is not root and sudo wants a password (or does not allow roommated).
  needs_sudo,
  // The login's key may run only roommated commands (`roommated remote`).
  limited_key,
  // The command failed without saying why in JSON, or printed what this program cannot read.
  unreadable,
  // The SSH connection failed; `ssh` says how.
  connection,
};

struct ManagerError {
  Fail kind = Fail::unreadable;
  std::string key;
  std::string message;
  SshFail ssh = SshFail::closed;
};

template <typename T>
using Got = std::expected<T, ManagerError>;

ManagerError from_ssh(const SshError& e);

class Roommated {
public:
  Roommated(Runner& runner, bool sudo) : runner_(runner), sudo_(sudo) {}

  // The login's user id: 0 is root. Answered by `roommated remote` too.
  Got<int> uid();
  enum class Sudo { works, refused, not_installed };
  // Whether `sudo -n roommated` works for a login that is not root.
  Got<Sudo> check_sudo();

  Got<admin::StatusDoc> status();
  Got<admin::UserListDoc> users();
  // `server` is the address that goes into the profile; empty lets the server choose.
  Got<admin::UserAddedDoc> add_user(const std::string& name, const std::string& server);
  Got<admin::UserProfileDoc> link(const std::string& name, const std::string& server);
  Got<admin::UserChangedDoc> remove_user(const std::string& name);
  Got<admin::UserChangedDoc> set_enabled(const std::string& name, bool enabled);
  Got<admin::SettingListDoc> settings();
  // Settings and their values as an operator types them, lists comma-separated; saved together or not at
  // all. roommated checks and converts them.
  Got<admin::SettingDoc> set(const std::map<std::string, std::string>& changes);
  Got<admin::SettingDoc> unset(const std::string& key);
  Got<admin::SettingDoc> import_certificate(const std::string& pem);
  Got<admin::CatalogDoc> catalog();
  // `addresses` as typed: sites, IPv4 ranges and network numbers. roommated checks them.
  // `list` is the community list the service follows, or empty.
  Got<admin::ServiceAddedDoc> add_service(const std::string& name, const std::string& addresses,
                                          const std::string& list);
  Got<admin::ServiceRemovedDoc> remove_service(const std::string& id);
  Got<admin::RefreshDoc> refresh_catalog();
  Got<admin::SelftestDoc> selftest();
  // `roommated restart`: checks the configuration, then restarts the service (or starts it).
  Got<void> restart();

  // The login's ~/.ssh/authorized_keys, read and written directly (a limited key cannot).
  Got<std::string> read_authorized_keys();
  Got<void> write_authorized_keys(const std::string& text);

  // The command line run for these roommated arguments.
  std::string command(const std::vector<std::string>& args) const;

private:
  Got<Output> raw(const std::vector<std::string>& args, std::string_view input = {});
  template <typename T>
  Got<T> json(const std::vector<std::string>& args, std::initializer_list<int> ok_codes = {0},
              std::string_view input = {});

  Runner& runner_;
  bool sudo_;
};

// What an error reply looks like: an object with `error` and nothing else (a broken server's status
// also has an `error` field, among others, and is not one).
std::optional<admin::ErrorBody> error_reply(std::string_view json);

// A setting's value in the form an operator types it: text as is, lists comma-separated.
std::string value_text(const admin::ConfigValue& v);

}
