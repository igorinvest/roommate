#!/bin/sh
# Formats the C++ code with the settings in .clang-format. With --check it changes nothing and fails
# when a file is not formatted.
set -eu
cd "$(dirname "$0")/.."
if [ "$(uname)" = Darwin ]; then
  formatter=$(xcrun --find clang-format)
else
  formatter=$(command -v clang-format) || { echo "clang-format is not installed" >&2; exit 1; }
fi
case "${1:-}" in
  "") mode=-i ;;
  --check) mode="--dry-run --Werror" ;;
  *) echo "usage: tools/format.sh [--check]" >&2; exit 2 ;;
esac
# shellcheck disable=SC2086
git ls-files -z --cached --others --exclude-standard '*.cpp' '*.hpp' '*.h' ':!third_party' | xargs -0 "$formatter" $mode
