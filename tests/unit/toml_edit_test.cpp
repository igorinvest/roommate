#include <gtest/gtest.h>

#include "config/toml_edit.hpp"

using namespace roommated;

TEST(TomlText, SetKeepsCommentsAndOtherLines) {
  TomlText t("# top\n[a]\nx = 1  # why\ny = [\n  \"p\",\n  \"q\",\n]\n\n# about b\n[b]\nz = \"s\"\n");
  EXPECT_EQ(t.raw("a", "x"), "1");
  EXPECT_EQ(t.raw("a", "y"), "[ \"p\", \"q\", ]");
  EXPECT_EQ(t.keys("a"), (std::vector<std::string>{"x", "y"}));
  t.set("a", "x", "2");
  t.set("a", "y", toml_strs({"r"}));
  t.set("a", "w", "true");
  t.set("a", "enabled", "false");
  t.set("c", "v", toml_str("a\"b"));
  EXPECT_EQ(t.text(),
            "# top\n[a]\nenabled = false\nx = 2  # why\ny = [\"r\"]\nw = true\n\n# about b\n[b]\nz = \"s\"\n"
            "\n[c]\nv = \"a\\\"b\"\n");
  t.remove("a", "w");
  EXPECT_FALSE(t.raw("a", "w"));
}
