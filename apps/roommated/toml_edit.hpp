#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace roommated {

class TomlText {
public:
  explicit TomlText(std::string_view text);

  std::string text() const;
  std::vector<std::string> keys(std::string_view section) const;
  std::optional<std::string> raw(std::string_view section, std::string_view key) const;
  void set(std::string_view section, std::string_view key, const std::string& value);
  void remove(std::string_view section, std::string_view key);

private:
  struct Span {
    std::size_t first;
    std::size_t last;
  };
  std::optional<std::size_t> header(std::string_view section) const;
  std::size_t section_end(std::size_t header) const;
  std::optional<Span> find(std::string_view section, std::string_view key) const;

  std::vector<std::string> lines_;
};

std::string toml_str(std::string_view s);
std::string toml_strs(const std::vector<std::string>& v);

}
