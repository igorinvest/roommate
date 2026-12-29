#!/usr/bin/env bash
set -euo pipefail

P=${ROOMMATE_E2E_PREFIX:-vpne2e}
NS_C=$P-client
NS_I=$P-isp
NS_S=$P-server
NS_N=$P-internet
# Of the suite with several servers.
NS_MORE="$P-s1 $P-s2 $P-s3 $P-s4"

CLIENT_IP=10.200.1.2
ISP_CLIENT_IP=10.200.1.1
CLIENT_IP2=10.200.2.2
ISP_CLIENT_IP2=10.200.2.1
ISP_SERVER_IP=198.51.100.1
SERVER_IP=198.51.100.10
SERVER_NET_IP=203.0.113.1
INTERNET_IP=203.0.113.10
INTERNET_IP2=203.0.113.11
DOMESTIC_IP=192.0.2.10
RESOLVER_IP=203.0.113.53

STATE_DIR=${ROOMMATE_E2E_STATE:-/run/$P}

ns() { ip netns exec "$1" "${@:2}"; }

LINK_N=0
link() {
  local a=$1 a_if=$2 b=$3 b_if=$4
  LINK_N=$((LINK_N + 1))
  local ta=${P}a$LINK_N tb=${P}b$LINK_N
  ip link add "$ta" type veth peer name "$tb"
  ip link set "$ta" netns "$a"
  ip link set "$tb" netns "$b"
  ns "$a" ip link set "$ta" name "$a_if"
  ns "$b" ip link set "$tb" name "$b_if"
  ns "$a" ip link set "$a_if" up
  ns "$b" ip link set "$b_if" up
}

net_up() {
  net_down >/dev/null 2>&1 || true
  mkdir -p "$STATE_DIR" "/etc/netns/$NS_C" "/etc/netns/$NS_S"
  printf '127.0.0.1 localhost\n%s sources.test\n' "$INTERNET_IP" >"/etc/netns/$NS_S/hosts"
  printf 'nameserver 192.0.2.53\n' >"/etc/netns/$NS_C/resolv.conf"
  for n in $NS_C $NS_I $NS_S $NS_N; do
    ip netns add "$n"
    ns "$n" ip link set lo up
    ns "$n" sysctl -qw net.ipv6.conf.all.disable_ipv6=1
  done

  link "$NS_C" eth0 "$NS_I" c0
  link "$NS_C" eth1 "$NS_I" c1
  link "$NS_I" s0 "$NS_S" eth0
  link "$NS_S" n0 "$NS_N" eth0

  ns "$NS_C" ip addr add $CLIENT_IP/30 dev eth0
  ns "$NS_C" ip addr add $CLIENT_IP2/30 dev eth1
  ns "$NS_C" ip route add default via $ISP_CLIENT_IP

  ns "$NS_I" ip addr add $ISP_CLIENT_IP/30 dev c0
  ns "$NS_I" ip addr add $ISP_CLIENT_IP2/30 dev c1
  ns "$NS_I" ip addr add $ISP_SERVER_IP/24 dev s0
  ns "$NS_I" ip link add dom0 type dummy
  ns "$NS_I" ip link set dom0 up
  ns "$NS_I" ip addr add $DOMESTIC_IP/24 dev dom0
  ns "$NS_I" sysctl -qw net.ipv4.ip_forward=1

  ns "$NS_S" ip addr add $SERVER_IP/24 dev eth0
  ns "$NS_S" ip addr add $SERVER_NET_IP/24 dev n0
  ns "$NS_S" ip route add 10.200.1.0/30 via $ISP_SERVER_IP
  ns "$NS_S" ip route add 10.200.2.0/30 via $ISP_SERVER_IP
  ns "$NS_S" sysctl -qw net.ipv4.ip_forward=1
  ns "$NS_S" nft -f - <<EOF
table inet vpne2e {
  chain forward {
    type filter hook forward priority 0; policy accept;
    iifname "eth0" oifname "n0" drop
  }
}
EOF

  ns "$NS_N" ip addr add $INTERNET_IP/24 dev eth0
  ns "$NS_N" ip addr add $INTERNET_IP2/24 dev eth0
  ns "$NS_N" ip addr add $RESOLVER_IP/24 dev eth0
  ns "$NS_N" ip route add default via $SERVER_NET_IP
}

net_pids() {
  local n
  for n in $NS_C $NS_I $NS_S $NS_N $NS_MORE; do ip netns pids "$n" 2>/dev/null || true; done
}

net_down() {
  local n pids
  pids=$(net_pids)
  [[ -z $pids ]] || kill $pids 2>/dev/null || true
  # They may still write as they stop (the server saves its traffic counts), so wait before deleting.
  for n in $(seq 100); do
    pids=$(net_pids)
    [[ -n $pids ]] || break
    sleep 0.1
  done
  if [[ -n $pids ]]; then
    echo "still running after 10 s, killed: $(ps -o pid=,args= -p "$(echo $pids | tr ' ' ,)")" >&2
    kill -9 $pids 2>/dev/null || true
    sleep 0.2
  fi
  rm -rf "$STATE_DIR"
  for n in $NS_C $NS_I $NS_S $NS_N $NS_MORE; do ip netns del "$n" 2>/dev/null || true; done
  rm -rf "/etc/netns/$NS_C" "/etc/netns/$NS_S"
}

start_bg() {
  local name=$1 netns=$2
  shift 2
  ip netns exec "$netns" "$@" >"$STATE_DIR/$name.log" 2>&1 &
  echo $! >"$STATE_DIR/$name.pid"
}

# listening NETNS t|u PORT: something has the port open. (ss alone succeeds even when nothing does.)
listening() { [[ -n $(ns "$1" ss "-l$2nH" "sport = :$3") ]]; }
