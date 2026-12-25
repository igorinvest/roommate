#pragma once

// Command lines and names as roommated takes them, shared by roommated and the server manager: what
// the manager quotes, `roommated remote` splits back into the same words.

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace roommate::admin {

// Splits a command line as a shell would split words: spaces separate them, single quotes keep
// everything, double quotes keep everything but \" and \\, a backslash outside quotes keeps the next
// character. Nothing is expanded. Fails on an unclosed quote.
std::expected<std::vector<std::string>, std::string> split_command(std::string_view line);

// One word for a POSIX shell (and split_command): bare when it is plain, else in single quotes.
std::string quote(std::string_view word);
// The words joined into one command line, each quoted.
std::string command_line(const std::vector<std::string>& words);

// User names roommated takes: 1-64 of letters, digits, '.', '_' and '-'.
bool valid_user_name(std::string_view name);
inline constexpr std::string_view user_name_rule = "1-64 characters: letters, digits, '.', '_' or '-'";
// A name that follows the rule, made from free text ("Anna's MacBook" -> "Anna-s-MacBook").
std::string user_name_from(std::string_view text);

}
