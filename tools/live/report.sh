#!/usr/bin/env bash
set -euo pipefail
HOST=${ROOMMATE_TEST_HOST:?set ROOMMATE_TEST_HOST to the ssh alias of the test server}
LOG=${ROOMMATE_LOG:-$HOME/Library/Logs/roommate/client.log}
SINCE=${1:-"3 days ago"}
SERVICES=${ROOMMATE_TEST_SERVICES:-}

echo "== server ($SINCE)"
ssh -o BatchMode=yes "$HOST" "SINCE='$SINCE' SERVICES='$SERVICES' bash -s" <<'REMOTE'
j() { journalctl -u roommated --since "$SINCE" --no-pager -o short-iso "$@"; }
echo "service: $(systemctl is-active roommated), up since $(systemctl show roommated -p ActiveEnterTimestamp --value)"
echo "restarts: $(systemctl show roommated -p NRestarts --value)"
echo "sessions started: $(j | grep -c 'session started')   ended: $(j | grep -c 'session ended')   resumed: $(j | grep -c 'session resumed')"
echo "logins rejected: $(j | grep -c 'login rejected')   relayed to cover: $(j | grep -c 'relayed')"
echo "warnings/errors: $(j -p warning | grep -vc '^-- ')"
j -p warning | grep -v '^-- ' | tail -5
echo "first stats: $(j | grep ' stats ' | head -1 | cut -c1-240)"
echo "last stats:  $(j | grep ' stats ' | tail -1 | cut -c1-240)"
echo "memory_kb min/max: $(j | grep -o 'memory_kb=[0-9]*' | cut -d= -f2 | sort -n | sed -n '1p;$p' | tr '\n' ' ')"
if [ -n "$SERVICES" ]; then
  echo "other services:"
  for s in $SERVICES; do printf '  %s=%s' "$s" "$(systemctl is-active "$s")"; done; echo
fi
free -m | sed -n 2p
REMOTE

echo
echo "== client ($LOG)"
if [[ -f $LOG ]]; then
  echo "connected: $(grep -c ' connected' "$LOG")   reconnecting: $(grep -c ' reconnecting' "$LOG")   network changed: $(grep -c ' network changed' "$LOG")"
  echo "errors: $(grep -ciE 'error|gave up|rejected' "$LOG")"
  grep -iE 'error|gave up|rejected' "$LOG" | tail -5 || true
  echo "last stats: $(grep ' stats ' "$LOG" | tail -1)"
  echo "last line:  $(tail -1 "$LOG")"
else
  echo "no client log yet"
fi
