#!/usr/bin/env bash
set -uo pipefail

SRC=$(cd "$(dirname "$0")/../.." && pwd)
LAB=$SRC/build/lab
ROOMMATE=${ROOMMATE:-$SRC/build/mac/apps/roommate/roommate}
CFG=$LAB/roommate.toml
LOG=$LAB/mac-roommate.log
STATE=/var/run/roommate/state
OUT=$LAB/mac-report.txt

[[ $(id -u) -eq 0 ]] || { echo "run with sudo" >&2; exit 2; }
[[ -x $ROOMMATE ]] || { echo "build roommate first: cmake --build build/mac" >&2; exit 2; }
[[ -f $CFG ]] || { echo "start the lab server first: tools/vm.sh shell sudo tools/lab/server.sh up" >&2; exit 2; }
nc -z -G 2 127.0.0.1 9443 || { echo "lab server not reachable on 127.0.0.1:9443" >&2; exit 2; }

PASS=0
FAIL=0
PID=
: >"$OUT"

say() { echo "$*" | tee -a "$OUT"; }
check() {
  local name=$1
  shift
  if "$@" >>"$OUT" 2>&1; then
    PASS=$((PASS + 1))
    say "pass  $name"
  else
    FAIL=$((FAIL + 1))
    say "FAIL  $name"
  fi
}

dns_servers() { scutil --dns | awk '/^resolver #1/{f=1} f && /nameserver\[/{print $3} /^$/{if(f) exit}'; }
our_routes() { netstat -rn -f inet | awk -v t="$1" '$NF==t || $4==t' ; }
utun_name() { ifconfig | awk '/^utun[0-9]+:/{n=$1} /inet 10\.67\./{sub(":","",n); print n; exit}'; }
route_if() { route -n get "$1" 2>/dev/null | awk '/interface:/{print $2}'; }
limit() {
  local secs=$1
  shift
  "$@" &
  local p=$!
  ( sleep "$secs"; kill "$p" 2>/dev/null ) &
  local w=$!
  wait "$p" 2>/dev/null
  local rc=$?
  kill "$w" 2>/dev/null
  wait "$w" 2>/dev/null
  return $rc
}
resolve() { limit 8 dscacheutil -q host -a name "$1" | awk '/^ip_address:/{print $2; exit}'; }
fetch_hash() {
  local want got
  want=$(awk '{print $1}' "$LAB/www/SHA256SUMS")
  got=$(curl -fsS -m 20 "$1" | shasum -a 256 | awk '{print $1}')
  [[ $want == "$got" ]]
}
in_fake() { [[ $1 == 198.18.* || $1 == 198.19.* ]]; }

safety() {
  if [[ -n $PID ]] && kill -0 "$PID" 2>/dev/null; then
    kill -TERM "$PID" 2>/dev/null
    sleep 2
  fi
  [[ -f $STATE ]] && "$ROOMMATE" cleanup -c "$CFG" >/dev/null 2>&1
}
trap safety EXIT INT TERM

start_client() {
  : >"$LOG"
  "$ROOMMATE" up -c "$CFG" -v >"$LOG" 2>&1 &
  PID=$!
  for _ in $(seq 100); do
    grep -qE '^([0-9-]+ [0-9:]+ )?catalog' "$LOG" && [[ -n $(utun_name) ]] && return 0
    kill -0 "$PID" 2>/dev/null || return 1
    sleep 0.2
  done
  return 1
}

stop_client() {
  kill -TERM "$PID" 2>/dev/null
  for _ in $(seq 50); do
    kill -0 "$PID" 2>/dev/null || { PID=; return 0; }
    sleep 0.2
  done
  return 1
}

DNS_BEFORE=$(dns_servers | tr '\n' ' ')
DEF_BEFORE=$(route_if 0.0.0.0)
say "before: dns=[$DNS_BEFORE] default=$DEF_BEFORE"

check client.starts start_client
UT=$(utun_name)
say "interface: $UT"
sleep 1

check route.selected_prefix_into_tunnel bash -c "[[ \$(route -n get 203.0.113.80 | awk '/interface:/{print \$2}') == $UT ]]"
check route.fake_range_into_tunnel bash -c "[[ \$(route -n get 198.18.0.5 | awk '/interface:/{print \$2}') == $UT ]]"
check route.other_traffic_direct bash -c "[[ \$(route -n get 8.8.8.8 | awk '/interface:/{print \$2}') == $DEF_BEFORE ]]"
check route.server_untouched bash -c "[[ \$(route -n get 127.0.0.1 | awk '/interface:/{print \$2}') == lo0 ]]"
check dns.system_resolver_is_local bash -c "scutil --dns | grep -q 'nameserver\\[0\\] : 127.0.0.1'"
check dns.local_listener_answers bash -c "dig +time=3 +tries=1 @127.0.0.1 name.lab.test | grep -q 'status: NOERROR'"

NAME_IP=$(resolve name.lab.test)
say "name.lab.test -> $NAME_IP"
check dns.selected_name_gets_fake_ip in_fake "$NAME_IP"
check http.selected_name_loads fetch_hash http://name.lab.test/1m.bin
check http.selected_prefix_loads fetch_hash http://203.0.113.80/1m.bin
check icmp.selected_prefix limit 8 ping -c 3 -i 0.3 203.0.113.80
check dns.unselected_lab_name_not_tunneled bash -c "! dig +time=3 +tries=1 @127.0.0.1 other.lab.test +short | grep -q 203.0.113"
say "utun counters: $(netstat -I "$UT" -b | tail -1)"
if grep -q '^data_path = "stream"' "$CFG"; then
  # TCP ends in the client and crosses as streams; the server counts them (fake IP mapped).
  server_streams() { grep -oE ' streams=[0-9]+' "$LAB/roommated.log" | tail -1 | cut -d= -f2; }
  streams_grew() {
    local before
    before=$(server_streams)
    fetch_hash http://203.0.113.80/1m.bin || return 1
    sleep 3
    echo "streams before=${before:-0} after=$(server_streams)"
    [[ $(server_streams) -gt ${before:-0} ]]
  }
  refused_fast() {
    local start=$SECONDS out rc=0
    out=$(nc -v -z -G 6 "$1" "$2" 2>&1) || rc=$?
    echo "rc=$rc s=$((SECONDS - start)) $out"
    [[ $rc -ne 0 && $((SECONDS - start)) -le 2 ]] && grep -qi refused <<<"$out"
  }
  parallel_fetch() {
    local i rc=0 pids=()
    for i in 1 2 3 4 5 6; do fetch_hash http://name.lab.test/1m.bin & pids+=($!); done
    for i in "${pids[@]}"; do wait "$i" || rc=1; done
    return $rc
  }
  check stream.counted_by_server streams_grew
  check stream.fake_ip_6_parallel parallel_fetch
  check stream.closed_port_refused_fast refused_fast 203.0.113.80 81
  check stream.icmp_still_packets limit 8 ping -c 2 -i 0.3 203.0.113.80
fi
OTHER_IP=$(resolve apple.com)
say "apple.com -> $OTHER_IP"
check dns.other_name_real_ip bash -c "[[ -n '$OTHER_IP' ]] && ! [[ '$OTHER_IP' == 198.18.* || '$OTHER_IP' == 198.19.* ]]"
check http.other_site_direct curl -sS -m 15 -o /dev/null https://www.apple.com/
check dns.canary_nxdomain bash -c "dig +time=3 +tries=1 use-application-dns.net | grep -q 'status: NXDOMAIN'"

check stop.sigterm stop_client
sleep 1
check restore.dns bash -c "[[ \"\$(scutil --dns | awk '/^resolver #1/{f=1} f && /nameserver\\[/{print \$3} /^\$/{if(f) exit}' | tr '\\n' ' ')\" == '$DNS_BEFORE' ]]"
check restore.interface_gone bash -c "[[ -z \$(ifconfig | grep -c 'inet 10.67.' | grep -v '^0\$') ]]"
check restore.no_fake_route bash -c "! netstat -rn -f inet | grep -q '^198.18'"
check restore.no_state_file test ! -e "$STATE"
check restore.default_route bash -c "[[ \$(route -n get 0.0.0.0 | awk '/interface:/{print \$2}') == $DEF_BEFORE ]]"

check crash.starts start_client
sleep 1
kill -9 "$PID" 2>/dev/null
PID=
sleep 1
check crash.state_left_behind test -e "$STATE"
check crash.cleanup "$ROOMMATE" cleanup -c "$CFG"
check crash.restore_dns bash -c "[[ \"\$(scutil --dns | awk '/^resolver #1/{f=1} f && /nameserver\\[/{print \$3} /^\$/{if(f) exit}' | tr '\\n' ' ')\" == '$DNS_BEFORE' ]]"
check crash.no_fake_route bash -c "! netstat -rn -f inet | grep -q '^198.18'"
check crash.other_site_works curl -sS -m 15 -o /dev/null https://www.apple.com/

say "passed $PASS, failed $FAIL (details: $OUT, client log: $LOG)"
[[ $FAIL -eq 0 ]]
