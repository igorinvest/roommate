#!/usr/bin/env bash
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
source "$HERE/net.sh"

SUITE=local
TRANSPORT=ws
BUILD=${ROOMMATE_BUILD_DIR:-}
KEEP=0
REPORT=${ROOMMATE_E2E_REPORT:-$PWD/e2e-report.json}

while [[ $# -gt 0 ]]; do
  case $1 in
    --suite) SUITE=$2; shift 2 ;;
    --transport) TRANSPORT=$2; shift 2 ;;
    --build) BUILD=$2; shift 2 ;;
    --keep) KEEP=1; shift ;;
    --report) REPORT=$2; shift 2 ;;
    --down) net_down; exit 0 ;;
    *) echo "usage: run.sh [--suite local|real|all] [--transport ws|quic|switch|all] [--build DIR] [--keep] [--report FILE] [--down]" >&2; exit 2 ;;
  esac
done

[[ $(id -u) -eq 0 ]] || { echo "needs root; skipped" >&2; exit 77; }

NET_HELPER=$BUILD/tests/e2e/net_helper
[[ -x $NET_HELPER ]] || { echo "no $NET_HELPER: build with ROOMMATE_BUILD_TESTS and pass --build DIR" >&2; exit 2; }
command -v jq >/dev/null || { echo "needs jq (apt install jq)" >&2; exit 2; }

RESULTS=()
FAILED=0

check() {
  local name=$1
  shift
  local start end status
  start=$(date +%s%N)
  if "$@" >"$STATE_DIR/check-$name.log" 2>&1; then status=pass; else status=fail; FAILED=$((FAILED + 1)); fi
  end=$(date +%s%N)
  RESULTS+=("{\"check\":\"$name\",\"transport\":\"$TRANSPORT\",\"status\":\"$status\",\"ms\":$(((end - start) / 1000000))}")
  printf '%-40s %s\n' "$name" "$status"
  if [[ $status == fail ]]; then sed 's/^/    /' "$STATE_DIR/check-$name.log" | tail -20; fi
}

expect_fail() { ! "$@"; }

make_site() {
  local root=$STATE_DIR/www
  mkdir -p "$root"
  head -c 1024 /dev/urandom >"$root/1k.bin"
  head -c $((1024 * 1024)) /dev/urandom >"$root/1m.bin"
  head -c $((8 * 1024 * 1024)) /dev/urandom >"$root/8m.bin"
  head -c $((32 * 1024 * 1024)) /dev/urandom >"$root/32m.bin"
  (cd "$root" && sha256sum *.bin >SHA256SUMS)
  echo "$root"
}

fetch_and_hash() {
  local netns=$1 url=$2 file=$3
  local want got
  want=$(grep " $file\$" "$STATE_DIR/www/SHA256SUMS" | cut -d' ' -f1)
  got=$(ns "$netns" curl -fsS --max-time 30 "$url/$file" | sha256sum | cut -d' ' -f1)
  [[ $want == "$got" ]]
}

cleanup() { [[ $KEEP -eq 1 ]] || net_down; }
trap cleanup EXIT

net_up
WWW=$(make_site)
start_bg http-internet "$NS_N" "$NET_HELPER" http-files 0.0.0.0 80 "$WWW"
start_bg http-domestic "$NS_I" "$NET_HELPER" http-files $DOMESTIC_IP 80 "$WWW"
for _ in $(seq 50); do
  ns "$NS_N" curl -fsS -o /dev/null http://$INTERNET_IP/1k.bin 2>/dev/null && break
  sleep 0.1
done

check net.client_reaches_server ns "$NS_C" ping -c1 -W1 $SERVER_IP
check net.client_has_no_internet expect_fail ns "$NS_C" curl -fsS --max-time 2 -o /dev/null http://$INTERNET_IP/1k.bin
check net.server_reaches_internet fetch_and_hash "$NS_S" http://$INTERNET_IP 1m.bin
check net.client_reaches_domestic fetch_and_hash "$NS_C" http://$DOMESTIC_IP 1m.bin

if [[ -n $BUILD && -x $HERE/suite-$SUITE.sh ]]; then
  source "$HERE/suite-$SUITE.sh"
fi

{
  printf '{"suite":"%s","transport":"%s","failed":%d,"results":[' "$SUITE" "$TRANSPORT" "$FAILED"
  (IFS=,; printf '%s' "${RESULTS[*]}")
  printf ']}\n'
} >"$REPORT"

echo "failed: $FAILED"
[[ $FAILED -eq 0 ]]
