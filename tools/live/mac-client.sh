#!/usr/bin/env bash
set -euo pipefail
SRC=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ROOMMATE_BIN:-$(ls -td "$SRC"/build/dist/roommate-client-*-macos-arm64/roommate 2>/dev/null | head -1)}
[[ -x $BIN ]] || { echo "no client found: unpack tools/mac-package.sh output in build/dist, or set ROOMMATE_BIN" >&2; exit 2; }
CONFIG=${ROOMMATE_CONFIG:-$HOME/.config/roommate/client.toml}
LOG=${ROOMMATE_LOG:-$HOME/Library/Logs/roommate/client.log}
PIDFILE=$(dirname "$LOG")/client.pid

case ${1:-} in
  start)
    [[ $EUID -eq 0 ]] || { echo "run with sudo" >&2; exit 2; }
    mkdir -p "$(dirname "$LOG")"
    if [[ -f $PIDFILE ]] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
      echo "already running (pid $(cat "$PIDFILE"))"
      exit 0
    fi
    nohup "$BIN" up -c "$CONFIG" >>"$LOG" 2>&1 &
    echo $! >"$PIDFILE"
    chown "${SUDO_USER:-root}" "$LOG" "$PIDFILE" 2>/dev/null || true
    echo "started (pid $!), log: $LOG"
    ;;
  stop)
    [[ $EUID -eq 0 ]] || { echo "run with sudo" >&2; exit 2; }
    if [[ -f $PIDFILE ]] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
      kill -TERM "$(cat "$PIDFILE")"
      for _ in $(seq 20); do kill -0 "$(cat "$PIDFILE")" 2>/dev/null || break; sleep 0.5; done
    fi
    rm -f "$PIDFILE"
    "$BIN" cleanup -c "$CONFIG" >>"$LOG" 2>&1 || true
    echo stopped
    ;;
  status)
    if [[ -f $PIDFILE ]] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
      echo "running (pid $(cat "$PIDFILE"))"
    else
      echo "not running"
    fi
    tail -n 5 "$LOG" 2>/dev/null || true
    ;;
  *)
    echo "usage: sudo $0 start|stop   or   $0 status" >&2
    exit 2
    ;;
esac
