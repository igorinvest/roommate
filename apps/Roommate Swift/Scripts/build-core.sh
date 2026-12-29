#!/bin/bash
# Builds the Roommate client library for the Network Extension and merges it with its dependencies
# into one static library: $OUT/libroommate_apple.a. Xcode runs it before compiling the extension;
# it also runs on its own:  Scripts/build-core.sh [Debug|Release] [macosx|iphoneos|iphonesimulator]
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../.." && pwd)
CONFIG=${CONFIGURATION:-${1:-Debug}}
# macosx, iphoneos or iphonesimulator: Xcode sets it; on its own, the second argument.
PLATFORM=${PLATFORM_NAME:-${2:-macosx}}
case "$PLATFORM" in
  macosx)
    SYSTEM=(); DEPLOY=${MACOSX_DEPLOYMENT_TARGET:-13.0}; DEFAULT_ARCHS=$(uname -m) ;;
  iphoneos|iphonesimulator)
    # Only static libraries are built: no test programs, which would need signing.
    SYSTEM=(-DCMAKE_SYSTEM_NAME=iOS -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_MACOSX_BUNDLE=OFF)
    DEPLOY=${IPHONEOS_DEPLOYMENT_TARGET:-17.0}; DEFAULT_ARCHS=arm64 ;;
  *) echo "error: unsupported platform $PLATFORM"; exit 1 ;;
esac
ARCHS_LIST=${ARCHS:-$DEFAULT_ARCHS}
ARCH_KEY=$(echo "$ARCHS_LIST" | tr ' ' '-')
B="$SRC/build/xcode-$PLATFORM-$(echo "$CONFIG" | tr '[:upper:]' '[:lower:]')-$ARCH_KEY"
OUT=${ROOMMATE_CORE_DIR:-$B}

# Xcode runs scripts with a short PATH: find cmake where Homebrew and MacPorts put it.
export PATH="/opt/homebrew/bin:/usr/local/bin:/opt/local/bin:$PATH"
# Xcode's own compiler and SDK, not whatever the environment picked.
export CC=$(xcrun -f clang) CXX=$(xcrun -f clang++)
unset SDKROOT_FOR_CMAKE

command -v cmake >/dev/null || { echo "error: cmake not found (brew install cmake)"; exit 1; }

case "$CONFIG" in
  Release) TYPE=Release ;;
  *) TYPE=RelWithDebInfo ;;
esac

# Again when this script has changed: its options may be others now.
if [[ ! -f "$B/CMakeCache.txt" || "$0" -nt "$B/CMakeCache.txt" ]]; then
  cmake -S "$SRC" -B "$B" \
    -DCMAKE_BUILD_TYPE="$TYPE" \
    -DCMAKE_OSX_ARCHITECTURES="$(echo "$ARCHS_LIST" | tr ' ' ';')" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOY" \
    -DCMAKE_OSX_SYSROOT="$(xcrun --sdk "$PLATFORM" --show-sdk-path)" ${SYSTEM[@]+"${SYSTEM[@]}"} \
    -DROOMMATE_BUILD_SERVER=OFF -DROOMMATE_BUILD_CLI=OFF \
    -DROOMMATE_BUILD_APP_TUNNEL=ON >/dev/null
  touch "$B/CMakeCache.txt"
fi
# The tunnel (for the extension) and the server manager (for the app).
cmake --build "$B" --target roommate_platform_app roommate_manager -j "$(sysctl -n hw.ncpu)"

# Every static library the target needed, merged into one. Only what the extension calls is linked.
LIBS=()
while IFS= read -r f; do LIBS+=("$f"); done < <(find "$B" -name '*.a' ! -name 'libroommate_apple.a' ! -path '*googletest*' | sort)
mkdir -p "$OUT"
STAMP="$OUT/libroommate_apple.a"
# Merge again when a library changed or the build directory (architectures) is a different one.
if [[ ! -f "$STAMP" ]] || [[ "$(cat "$OUT/.source" 2>/dev/null)" != "$B" ]] ||
   [[ -n $(find "${LIBS[@]}" -newer "$STAMP" 2>/dev/null | head -1) ]]; then
  libtool -static -no_warning_for_no_symbols -o "$STAMP.tmp" "${LIBS[@]}" 2>&1 | grep -v 'same member name' || true
  mv "$STAMP.tmp" "$STAMP"
  echo "$B" > "$OUT/.source"
fi
echo "built $STAMP"
