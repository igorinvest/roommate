#!/bin/sh
# Puts the extension for one browser together: the common part and the browser's own.
#   ./build.sh chrome [FOLDER]     default: build/browser/chrome in the repository
set -eu
here=$(cd "$(dirname "$0")" && pwd)
browser=${1:-}
if [ ! -f "$here/$browser/manifest.json" ]; then
  echo "usage: build.sh BROWSER [FOLDER], where BROWSER is a folder here with a manifest.json" >&2
  exit 2
fi
out=${2:-$here/../../build/browser/$browser}
mkdir -p "$out"
out=$(cd "$out" && pwd)
# Only a folder that this script made, or an empty one, is replaced.
if [ -n "$(ls -A "$out")" ] && [ ! -f "$out/common/main.js" ]; then
  echo "$out holds something else; choose another folder" >&2
  exit 1
fi
rm -rf "$out/common"
cp -R "$here/common" "$out/common"
cp "$here/$browser"/* "$out/"
echo "$out"
