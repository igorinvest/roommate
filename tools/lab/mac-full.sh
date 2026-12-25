#!/usr/bin/env bash
set -uo pipefail

SRC=$(cd "$(dirname "$0")/../.." && pwd)
LAB=$SRC/build/lab
ROOMMATE=${ROOMMATE:-$SRC/build/mac/apps/roommate/roommate}
CFG=$LAB/roommate.toml
LOG=$LAB/mac-full-roommate.log
STATE=/var/run/roommate/state
OUT=$LAB/mac-full-report.txt
LEAK=$LAB/mac-full-leak.pcap
UTCAP=$LAB/mac-full-utun.pcap
SWITCH=0
[[ ${1:-} == --switch ]] && SWITCH=1

[[ $(id -u) -eq 0 ]] || { echo "run with sudo" >&2; exit 2; }
[[ -x $ROOMMATE ]] || { echo "build roommate first: cmake --build build/mac" >&2; exit 2; }
grep -q '^routing = "full"' "$CFG" 2>/dev/null ||
  { echo "start the lab in full mode first: tools/vm.sh shell sudo tools/lab/server.sh up full" >&2; exit 2; }
nc -z -G 2 127.0.0.1 9443 || { echo "lab server not reachable on 127.0.0.1:9443" >&2; exit 2; }

PASS=0
FAIL=0
PID=
DUMP=
WIFI=
WIFI_OFF=0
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

dns_servers() { scutil --dns | awk '/^resolver #1/{f=1} f && /nameserver\[/{print $3} /^$/{if(f) exit}' | tr '\n' ' '; }
utun_name() { ifconfig | awk '/^utun[0-9]+:/{n=$1} /inet 10\.67\./{sub(":","",n); print n; exit}'; }
route_if() { route -n get "$1" 2>/dev/null | awk '/interface:/{print $2}'; }
in_pkts() { netstat -I "$1" | awk '/ 10\.67\./{print $5; exit}'; }
tcp_dups() { netstat -s -p tcp | awk '/completely duplicate packets/{print $1; exit}'; }
reject6_present() { netstat -rn -f inet6 | awk '$1=="::/1" || $1=="8000::/1"' | grep -q .; }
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
pcap_count() { tcpdump -nr "$1" "$2" 2>/dev/null | wc -l | tr -d ' '; }

safety() {
  [[ -n $DUMP ]] && kill "$DUMP" 2>/dev/null
  if [[ $WIFI_OFF -eq 1 && -n $WIFI ]]; then
    networksetup -setairportpower "$WIFI" on
  fi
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
    grep -qE '^([0-9-]+ [0-9:]+ )?connected' "$LOG" && [[ -n $(utun_name) ]] && return 0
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

restored() {
  local tag=$1
  check "$tag.dns" bash -c "[[ \"\$(scutil --dns | awk '/^resolver #1/{f=1} f && /nameserver\\[/{print \$3} /^\$/{if(f) exit}' | tr '\\n' ' ')\" == '$DNS_BEFORE' ]]"
  check "$tag.interface_gone" bash -c "! ifconfig | grep -q 'inet 10.67.'"
  check "$tag.no_split_default" bash -c "! netstat -rn -f inet | awk '\$1==\"0/1\" || \$1==\"128.0/1\"' | grep -q ."
  check "$tag.no_ipv6_reject" bash -c "! { netstat -rn -f inet6 | awk '\$1==\"::/1\" || \$1==\"8000::/1\"' | grep -q .; }"
  check "$tag.default_route" bash -c "[[ \$(route -n get 0.0.0.0 | awk '/interface:/{print \$2}') == $DEF_BEFORE ]]"
  check "$tag.no_state_file" test ! -e "$STATE"
  check "$tag.internet_works" curl -sS -m 15 -o /dev/null https://www.apple.com/
}

DNS_BEFORE=$(dns_servers)
DEF_BEFORE=$(route_if 0.0.0.0)
V6_BEFORE=$(route -n get -inet6 2606:4700:4700::1111 2>/dev/null | awk '/interface:/{print $2}')
say "before: dns=[$DNS_BEFORE] default=$DEF_BEFORE ipv6-route=${V6_BEFORE:-none}"

check client.starts start_client
UT=$(utun_name)
say "interface: $UT"
sleep 1

tcpdump -i "$DEF_BEFORE" -n -U -w "$LEAK" 'not ether multicast and not ether broadcast' >/dev/null 2>&1 &
DUMP=$!
sleep 1

check route.public_into_tunnel bash -c "[[ \$(route -n get 8.8.8.8 | awk '/interface:/{print \$2}') == $UT ]]"
check route.lab_into_tunnel bash -c "[[ \$(route -n get 203.0.113.80 | awk '/interface:/{print \$2}') == $UT ]]"
check route.server_untouched bash -c "[[ \$(route -n get 127.0.0.1 | awk '/interface:/{print \$2}') == lo0 ]]"
check ipv6.reject_routes reject6_present
check ipv6.connect_fails bash -c "! curl -6 -sS -m 5 -o /dev/null 'https://[2606:4700:4700::1111]/'"
check dns.system_resolver_is_local bash -c "scutil --dns | grep -q 'nameserver\\[0\\] : 127.0.0.1'"
check dns.listener_answers bash -c "[[ \$(dig +time=3 +tries=1 @127.0.0.1 name.lab.test +short) == 203.0.113.81 ]]"
NAME_IP=$(resolve name.lab.test)
say "name.lab.test -> $NAME_IP"
check dns.system_lookup_via_lab_resolver test "$NAME_IP" == 203.0.113.81
check dns.public_name_answered_by_lab bash -c "dig +time=3 +tries=1 apple.com | grep -q 'status: NXDOMAIN'"
check http.by_name fetch_hash http://name.lab.test/1m.bin
check http.by_address fetch_hash http://203.0.113.80/1m.bin
check internet.blocked_by_lab bash -c "! curl -sS -m 5 -o /dev/null https://1.1.1.1/"

IN0=$(in_pkts "$UT")
DUP0=$(tcp_dups)
tcpdump -i "$UT" -n -U -w "$UTCAP" icmp >/dev/null 2>&1 &
UTDUMP=$!
sleep 1
limit 15 ping -c 10 -i 0.2 203.0.113.80 >"$LAB/mac-full-ping.txt" 2>&1
sleep 1
kill "$UTDUMP" 2>/dev/null
wait "$UTDUMP" 2>/dev/null
IN1=$(in_pkts "$UT")
fetch_hash http://203.0.113.80/1m.bin >/dev/null 2>&1
DUP1=$(tcp_dups)
cat "$LAB/mac-full-ping.txt" >>"$OUT"
REPLIES=$(grep -c 'bytes from' "$LAB/mac-full-ping.txt")
SEEN=$(pcap_count "$UTCAP" 'icmp[icmptype] == icmp-echoreply')
say "counters: 10 pings, $REPLIES replies printed, $SEEN replies seen on $UT, input counter +$((IN1 - IN0)); tcp duplicate packets +$((DUP1 - DUP0)) over a 1 MB download"
check icmp.ten_replies test "$REPLIES" -eq 10
check icmp.no_duplicate_replies bash -c "! grep -q DUP '$LAB/mac-full-ping.txt'"
check icmp.each_reply_once_on_utun test "$SEEN" -eq 10
check tcp.no_duplicate_segments test "$((DUP1 - DUP0))" -lt 100

if [[ $SWITCH -eq 1 ]]; then
  WIFI=$(networksetup -listallhardwareports | awk '/Hardware Port: Wi-Fi/{getline; print $2; exit}')
  if [[ -n $WIFI && $WIFI == "$DEF_BEFORE" ]]; then
    kill "$DUMP" 2>/dev/null
    wait "$DUMP" 2>/dev/null
    DUMP=
    say "switch: turning $WIFI off"
    networksetup -setairportpower "$WIFI" off
    WIFI_OFF=1
    sleep 4
    check switch.tunnel_alive_without_wifi fetch_hash http://203.0.113.80/1m.bin
    say "switch: turning $WIFI on"
    networksetup -setairportpower "$WIFI" on
    WIFI_OFF=0
    for _ in $(seq 60); do
      [[ $(route_if 0.0.0.0) != "" && $(route -n get default 2>/dev/null | awk '/interface:/{print $2}') == "$WIFI" ]] && break
      sleep 1
    done
    sleep 5
    check switch.wifi_back bash -c "netstat -rn -f inet | awk '\$1==\"default\"{print \$NF}' | grep -qx $WIFI"
    check switch.client_running kill -0 "$PID"
    check switch.resolver_still_local bash -c "scutil --dns | grep -q 'nameserver\\[0\\] : 127.0.0.1'"
    check switch.public_still_tunneled bash -c "[[ \$(route -n get 8.8.8.8 | awk '/interface:/{print \$2}') == \$(ifconfig | awk '/^utun[0-9]+:/{n=\$1} /inet 10\\.67\\./{sub(\":\",\"\",n); print n; exit}') ]]"
    check switch.ipv6_still_blocked reject6_present
    check switch.lab_loads fetch_hash http://name.lab.test/1m.bin
    tcpdump -i "$DEF_BEFORE" -n -U -w "$LEAK" 'not ether multicast and not ether broadcast' >/dev/null 2>&1 &
    DUMP=$!
    sleep 1
    dig +time=3 +tries=1 apple.com >/dev/null 2>&1
    resolve name.lab.test >/dev/null
    fetch_hash http://203.0.113.80/1m.bin >/dev/null 2>&1
    curl -sS -m 5 -o /dev/null https://1.1.1.1/ >/dev/null 2>&1
    curl -6 -sS -m 5 -o /dev/null 'https://[2606:4700:4700::1111]/' >/dev/null 2>&1
  else
    say "switch: skipped (default interface $DEF_BEFORE is not Wi-Fi)"
  fi
fi

if [[ -n $DUMP ]]; then
  sleep 1
  kill "$DUMP" 2>/dev/null
  wait "$DUMP" 2>/dev/null
  DUMP=
  check leak.no_dns_outside_tunnel test "$(pcap_count "$LEAK" 'port 53')" -eq 0
  check leak.no_test_traffic_outside_tunnel test "$(pcap_count "$LEAK" 'net 203.0.113.0/24 or host 8.8.8.8 or host 1.1.1.1')" -eq 0
  check leak.no_ipv6_outside_tunnel test "$(pcap_count "$LEAK" 'ip6 and not net fe80::/10')" -eq 0
  say "other unicast IPv4 on $DEF_BEFORE while tunneled (informational, by destination):"
  tcpdump -nr "$LEAK" 'ip and not (net 192.168.0.0/16 or net 10.0.0.0/8 or net 172.16.0.0/12)' 2>/dev/null |
    awk '{print $5}' | sed 's/\.[0-9]*:$//; s/:$//' | sort | uniq -c | sort -rn | head -10 | tee -a "$OUT"
fi

check stop.sigterm stop_client
sleep 1
restored restore

check crash.starts start_client
sleep 1
kill -9 "$PID" 2>/dev/null
PID=
sleep 1
check crash.state_left_behind test -e "$STATE"
check crash.cleanup "$ROOMMATE" cleanup -c "$CFG"
sleep 1
restored crash

say "passed $PASS, failed $FAIL (details: $OUT, client log: $LOG)"
[[ $FAIL -eq 0 ]]
