#!/usr/bin/env bash
set -euo pipefail
SRC=$(cd "$(dirname "$0")/.." && pwd)
B=$SRC/build/mac-release
OUT=$SRC/build/dist
ARCH=$(uname -m)
[[ -f $B/CMakeCache.txt ]] || cmake -S "$SRC" -B "$B" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 >/dev/null
cmake --build "$B" --target roommate -j "$(sysctl -n hw.ncpu)"
STAGE=$(mktemp -d)
NAME=roommate-client-macos-$ARCH
mkdir -p "$STAGE/$NAME" "$OUT"
cp "$B/apps/roommate/roommate" "$STAGE/$NAME/roommate"
strip -x "$STAGE/$NAME/roommate"
codesign --force -s - "$STAGE/$NAME/roommate"
if strings "$STAGE/$NAME/roommate" | grep -qE "/Users/|$(whoami)"; then
  echo "local paths found in the binary" >&2
  exit 1
fi
tar --uid 0 --gid 0 --uname root --gname wheel -C "$STAGE" -czf "$OUT/$NAME.tar.gz" "$NAME"
rm -rf "$STAGE"
echo "$OUT/$NAME.tar.gz"
