#include "manager/roommated.hpp"

#include <charconv>
#include <cstdio>

#include "admin/words.hpp"

namespace roommate::manager {

namespace {

constexpr glz::opts lenient{.null_terminated = false, .error_on_unknown_keys = false};

std::string trimmed(std::string_view s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
    s.remove_suffix(1);
  }
  while (!s.empty() && (s.front() == ' ' || s.front() == '\n')) {
    s.remove_prefix(1);
  }
  return std::string(s);
}

ManagerError unreadable(const std::string& what, const Output& o) {
  auto detail = trimmed(o.err);
  return {Fail::unreadable, "",
          what + " failed (exit " + std::to_string(o.code) + ")" + (detail.empty() ? "" : ": " + detail)};
}

// `roommated remote` refusing what a limited key asked ("this key may only run …", "may not …").
bool refused_by_limited_key(const Output& o) { return o.err.find("this key may ") != std::string::npos; }

}

ManagerError from_ssh(const SshError& e) { return {Fail::connection, "", e.text, e.kind}; }

namespace replies {

struct Only {
  std::optional<admin::ErrorBody> error;
};

}

std::optional<admin::ErrorBody> error_reply(std::string_view json) {
  using replies::Only;
  // Strict: any other field means it is not an error reply.
  constexpr glz::opts strict{.null_terminated = false, .error_on_unknown_keys = true};
  Only o;
  auto body = trimmed(json);
  if (glz::read<strict>(o, body) || !o.error) {
    return std::nullopt;
  }
  return o.error;
}

std::string value_text(const admin::ConfigValue& v) {
  return std::visit(
      [](const auto& x) -> std::string {
        using X = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<X, std::string>) {
          return x;
        } else if constexpr (std::is_same_v<X, bool>) {
          return x ? "true" : "false";
        } else if constexpr (std::is_same_v<X, std::int64_t>) {
          return std::to_string(x);
        } else {
          std::string out;
          for (const auto& item : x) {
            if (!out.empty()) {
              out += ", ";
            }
            if constexpr (std::is_same_v<std::decay_t<decltype(item)>, std::string>) {
              out += item;
            } else {
              out += std::to_string(item);
            }
          }
          return out;
        }
      },
      v);
}

std::string Roommated::command(const std::vector<std::string>& args) const {
  std::vector<std::string> words{"roommated"};
  words.insert(words.end(), args.begin(), args.end());
  return (sudo_ ? "sudo -n " : "") + admin::command_line(words);
}

Got<Output> Roommated::raw(const std::vector<std::string>& args, std::string_view input) {
  auto out = runner_.run(command(args), input);
  if (!out) {
    return std::unexpected(from_ssh(out.error()));
  }
  if (out->code == 127) {
    return std::unexpected(ManagerError{Fail::not_installed, "", "Roommate is not installed on this server"});
  }
  if (sudo_ && out->code == 1 && out->err.find("sudo:") != std::string::npos) {
    return std::unexpected(
        ManagerError{Fail::needs_sudo, "", "the login is not root and sudo asks for a password for roommated"});
  }
  if (refused_by_limited_key(*out)) {
    return std::unexpected(ManagerError{Fail::limited_key, "", trimmed(out->err)});
  }
  return *out;
}

template <typename T>
Got<T> Roommated::json(const std::vector<std::string>& args, std::initializer_list<int> ok_codes,
                       std::string_view input) {
  auto out = raw(args, input);
  if (!out) {
    return std::unexpected(out.error());
  }
  if (auto e = error_reply(out->out)) {
    return std::unexpected(ManagerError{Fail::server, e->key, e->message});
  }
  const std::string what = "roommated " + (args.empty() ? std::string() : args.front());
  if (std::find(ok_codes.begin(), ok_codes.end(), out->code) == ok_codes.end()) {
    return std::unexpected(unreadable(what, *out));
  }
  T doc{};
  if (glz::read<lenient>(doc, out->out)) {
    return std::unexpected(ManagerError{Fail::unreadable, "", what + " printed something this program cannot read"});
  }
  return doc;
}

Got<int> Roommated::uid() {
  auto out = runner_.run("id -u");
  if (!out) {
    return std::unexpected(from_ssh(out.error()));
  }
  const auto text = trimmed(out->out);
  int v = -1;
  const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
  if (out->code != 0 || ec != std::errc() || p != text.data() + text.size()) {
    return std::unexpected(unreadable("id -u", *out));
  }
  return v;
}

Got<Roommated::Sudo> Roommated::check_sudo() {
  auto out = runner_.run("sudo -n roommated status --json");
  if (!out) {
    return std::unexpected(from_ssh(out.error()));
  }
  // 2: it ran, and the configuration has an error.
  if (out->code == 0 || out->code == 2) {
    return Sudo::works;
  }
  if (out->code == 127 || out->err.find("command not found") != std::string::npos) {
    return Sudo::not_installed;
  }
  return Sudo::refused;
}

Got<admin::StatusDoc> Roommated::status() { return json<admin::StatusDoc>({"status", "--json"}, {0, 2}); }

Got<admin::UserListDoc> Roommated::users() { return json<admin::UserListDoc>({"user", "list", "--json"}); }

Got<admin::UserAddedDoc> Roommated::add_user(const std::string& name, const std::string& server) {
  std::vector<std::string> args{"user", "add", name};
  if (!server.empty()) {
    args.insert(args.end(), {"--server", server});
  }
  args.emplace_back("--json");
  return json<admin::UserAddedDoc>(args, {0, 4});
}

Got<admin::UserProfileDoc> Roommated::link(const std::string& name, const std::string& server) {
  std::vector<std::string> args{"user", "link", name};
  if (!server.empty()) {
    args.insert(args.end(), {"--server", server});
  }
  args.emplace_back("--json");
  return json<admin::UserProfileDoc>(args);
}

Got<admin::UserChangedDoc> Roommated::remove_user(const std::string& name) {
  return json<admin::UserChangedDoc>({"user", "remove", name, "--json"}, {0, 4});
}

Got<admin::UserChangedDoc> Roommated::set_enabled(const std::string& name, bool enabled) {
  return json<admin::UserChangedDoc>({"user", enabled ? "enable" : "disable", name, "--json"}, {0, 4});
}

Got<admin::SettingListDoc> Roommated::settings() { return json<admin::SettingListDoc>({"config", "list", "--json"}); }

Got<admin::SettingDoc> Roommated::set(const std::map<std::string, std::string>& changes) {
  std::vector<std::string> args{"config", "set"};
  for (const auto& [key, value] : changes) {
    args.insert(args.end(), {key, value});
  }
  args.emplace_back("--json");
  return json<admin::SettingDoc>(args);
}

Got<admin::SettingDoc> Roommated::unset(const std::string& key) {
  return json<admin::SettingDoc>({"config", "unset", key, "--json"});
}

Got<admin::SettingDoc> Roommated::import_certificate(const std::string& pem) {
  return json<admin::SettingDoc>({"config", "import-certificate", "--json"}, {0}, pem);
}

Got<admin::CatalogDoc> Roommated::catalog() { return json<admin::CatalogDoc>({"catalog", "list", "--json"}); }

Got<admin::ServiceAddedDoc> Roommated::add_service(const std::string& name, const std::string& addresses,
                                                   const std::string& list) {
  // SSH takes a command of about 35 KB; a longer list goes to its standard input.
  constexpr std::size_t longest_word = 16 * 1024;
  const bool as_input = addresses.size() > longest_word;
  std::vector<std::string> args{"catalog", "add", name, as_input ? "-" : addresses};
  if (!list.empty()) {
    args.insert(args.end(), {"--list", list});
  }
  args.emplace_back("--json");
  return json<admin::ServiceAddedDoc>(args, {0, 4}, as_input ? std::string_view(addresses) : std::string_view());
}

Got<admin::ServiceRemovedDoc> Roommated::remove_service(const std::string& id) {
  return json<admin::ServiceRemovedDoc>({"catalog", "remove", id, "--json"}, {0, 4});
}

Got<admin::RefreshDoc> Roommated::refresh_catalog() {
  return json<admin::RefreshDoc>({"catalog", "refresh", "--json"}, {0, 4});
}

Got<admin::SelftestDoc> Roommated::selftest() { return json<admin::SelftestDoc>({"selftest", "--json"}, {0, 4}); }

Got<void> Roommated::restart() {
  auto out = runner_.run(command({"restart"}));
  if (!out) {
    return std::unexpected(from_ssh(out.error()));
  }
  if (refused_by_limited_key(*out)) {
    return std::unexpected(ManagerError{Fail::limited_key, "", trimmed(out->err)});
  }
  if (out->code != 0) {
    return std::unexpected(unreadable("roommated restart", *out));
  }
  return {};
}

Got<std::string> Roommated::read_authorized_keys() {
  auto out = runner_.run("cat ~/.ssh/authorized_keys");
  if (!out) {
    return std::unexpected(from_ssh(out.error()));
  }
  if (refused_by_limited_key(*out)) {
    return std::unexpected(ManagerError{Fail::limited_key, "", trimmed(out->err)});
  }
  if (out->code != 0) {
    return std::unexpected(unreadable("reading ~/.ssh/authorized_keys", *out));
  }
  return out->out;
}

Got<void> Roommated::write_authorized_keys(const std::string& text) {
  // Through a new file and a rename, so a broken connection cannot leave half a file.
  auto out = runner_.run(
      "umask 077 && cat > ~/.ssh/authorized_keys.roommate-new && mv ~/.ssh/authorized_keys.roommate-new "
      "~/.ssh/authorized_keys",
      text);
  if (!out) {
    return std::unexpected(from_ssh(out.error()));
  }
  if (refused_by_limited_key(*out)) {
    return std::unexpected(ManagerError{Fail::limited_key, "", trimmed(out->err)});
  }
  if (out->code != 0) {
    return std::unexpected(unreadable("writing ~/.ssh/authorized_keys", *out));
  }
  return {};
}

}
