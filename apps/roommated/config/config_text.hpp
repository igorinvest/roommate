#pragma once

#include <span>
#include <string_view>

namespace roommated {

// How a setting is shown to people: in the Roommate app's Settings panes, by `config keys` and in
// the docs. One entry per key of config_keys(), checked by a unit test.
struct SettingText {
  std::string_view key;      // section.name
  std::string_view label;    // a plain name: "Blocked ports"
  std::string_view pane;     // website, traffic, advanced; empty: only in the configuration file
  std::string_view explain;  // what it does and when to change it, 1-3 sentences
  std::string_view choices;  // fixed values, comma-separated; empty: free input
  std::string_view unit;     // "seconds", "bytes"; empty: none
};

std::span<const SettingText> setting_texts();
const SettingText* find_text(std::string_view key);

}
