#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "admin/words.hpp"

namespace roommated {

// `roommated remote` is the forced command of a limited SSH key:
//   command="/usr/sbin/roommated remote",restrict ssh-ed25519 AAAA... roommate-app ...
// It runs the command the client asked for (SSH_ORIGINAL_COMMAND) only if it is a roommated command
// that cannot reach files of the caller's choosing, so a stolen key cannot open a shell or write
// anywhere it likes.

using roommate::admin::split_command;

// The roommated arguments to run (without the program name), or why the command is refused.
// A leading `sudo -n` is dropped: the forced command already runs as the key's account.
std::expected<std::vector<std::string>, std::string> remote_args(const std::vector<std::string>& words);

// Settings that name a file or socket: a limited key may not change them.
bool path_setting(std::string_view dotted);

// Set while running a command for a limited key; the config command checks it.
bool limited_key();
void set_limited_key();

}
