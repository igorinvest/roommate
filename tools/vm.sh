#!/usr/bin/env bash
set -euo pipefail
VM=${ROOMMATE_VM:-vpn-dev}
LIMACTL=${LIMACTL:-$(command -v limactl || echo "$HOME/.local/bin/limactl")}
SRC=$(cd "$(dirname "$0")/.." && pwd)
PRESET=${1:-debug}
shift || true
case $PRESET in
  shell) exec "$LIMACTL" shell --workdir "$SRC" "$VM" "$@" ;;
  e2e) exec "$LIMACTL" shell --workdir "$SRC" "$VM" bash -c 'sudo ROOMMATE_BUILD_DIR=$HOME/b/debug ROOMMATE_E2E_REPORT=/tmp/e2e-report.json tests/e2e/run.sh "$@"' _ "$@" ;;
esac
"$LIMACTL" shell --workdir "$SRC" "$VM" bash -c "
  set -e
  B=\$HOME/b/$PRESET
  [[ -f \$B/CMakeCache.txt ]] || cmake --preset $PRESET -G Ninja -B \$B >/dev/null
  cmake --build \$B -j \$(nproc)
  if [[ '${1:-}' == test ]]; then ctest --test-dir \$B --output-on-failure; fi
"
