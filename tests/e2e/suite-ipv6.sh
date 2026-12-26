source "$HERE/lib.sh"

# IPv6 through the VPN (tunnel.ipv6). Sites are behind a router, because the server's own network is closed to clients.
SERVER6=2620:1::1
NEIGHBOUR6=2620:1::2
SITE6=2620:2::10
OTHER6=2620:3::10
TUNNEL6=fd72:6f6f:6d6d:6174:
FAKE6=fd72:6f6f:6d6d:6175:
GATEWAY=10.66.0.1

server_ipv6_on() {
  ns "$NS_S" sysctl -qw net.ipv6.conf.all.disable_ipv6=0 net.ipv6.conf.default.disable_ipv6=0
  ns "$NS_S" ip -6 addr replace $SERVER6/64 dev n0 nodad
  ns "$NS_S" ip -6 route replace default via $NEIGHBOUR6
}
ns "$NS_N" sysctl -qw net.ipv6.conf.all.disable_ipv6=0
ns "$NS_N" ip -6 addr add $NEIGHBOUR6/64 dev eth0 nodad
ns "$NS_N" ip -6 addr add $SITE6/128 dev eth0 nodad
ns "$NS_N" ip -6 addr add $OTHER6/128 dev eth0 nodad
start_bg http6 "$NS_N" "$NET_HELPER" http-files :: 8080 "$WWW"
start_bg udp-echo6 "$NS_N" "$NET_HELPER" udp-echo $SITE6 7
start_bg http6-mail "$NS_N" "$NET_HELPER" http-files :: 25 "$WWW"
wait_for 50 listening "$NS_N" t 8080

cat >"$STATE_DIR/catalog.toml" <<EOF
version = "1"
[[service]]
id = "six"
name = "Six"
domains = ["six.test", "both.test"]
prefixes = []
[[service]]
id = "listed"
name = "Listed"
domains = ["listed.test"]
prefixes = ["$OTHER6/128", "$INTERNET_IP2/32"]
EOF
DNS_ANSWERS="six.test=$SITE6 both.test=$INTERNET_IP both.test=$SITE6 listed.test=$OTHER6 site.test=$SITE6"

get6() { fetch_and_hash "$NS_C" "http://[$1]:8080" "${2:-1m.bin}"; }
connect6() { ns "$NS_C" timeout 8 "$NET_HELPER" connect "$1" "$2"; }
client_ip4() { ns "$NS_C" ip -4 -o addr show roommate0 | grep -oE 'inet [0-9.]+' | cut -d' ' -f2; }
has_address6() { ns "$NS_C" ip -6 addr show dev roommate0 | grep -q "inet6 $TUNNEL6"; }
no_address6() { ! has_address6; }
# What reaches the server's tunnel interface while a command runs.
seen_on_server() {
  local filter=$1 cap=$STATE_DIR/seen.pcap
  shift
  ns "$NS_S" timeout 5 tcpdump -U --immediate-mode -n -i roommated0 -w "$cap" "$filter" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  "$@" >&2 || true
  wait $dump || true
  tcpdump -n -r "$cap" 2>/dev/null
}

restart_server() {
  if [[ -f $STATE_DIR/roommated.pid ]]; then
    kill -TERM "$(cat "$STATE_DIR/roommated.pid")"
    wait_for 50 bash -c "! kill -0 $(cat "$STATE_DIR/roommated.pid") 2>/dev/null" || return 1
  fi
  write_server_config
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  wait_for 50 ns "$NS_S" ip link show roommated0 || return 1
  ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" $("$ROOMMATED" -c "$STATE_DIR/roommated.toml" --net-params)
}
stop_client() {
  kill -TERM "$(cat "$STATE_DIR/roommate.pid")"
  wait_for 50 bash -c "! kill -0 $(cat "$STATE_DIR/roommate.pid") 2>/dev/null"
}

server_ipv6_on
start_stack
give_ipv6
start_bg host-service6 "$NS_S" "$NET_HELPER" http-files :: 2223 "$STATE_DIR"

# --- Off, on a server that has IPv6: nothing of it is offered, and a client that sends it anyway gets nowhere.
start_client
check off.tunnel_up wait_for 100 tunnel_up
check off.client_gets_no_address no_address6
check off.ipv6_blocked wait_for 50 ipv6_blocked
forge_address() {
  ns "$NS_C" ip -6 addr replace "$TUNNEL6$(printf ':%x:%x' 0x0a42 "$(client_ip4 | cut -d. -f4)")/128" dev roommate0 nodad
  ns "$NS_C" ip -6 route replace $SITE6/128 dev roommate0
}
forged_packets_dropped() {
  local seen
  forge_address || return 1
  ns "$NS_C" ip -6 route get $SITE6 | grep 'dev roommate0' || return 1
  seen=$(seen_on_server ip6 bash -c "ip netns exec $NS_C ping -c2 -i0.2 -W1 $SITE6; ip netns exec $NS_C curl -s --max-time 2 -o /dev/null http://[$SITE6]:8080/1k.bin")
  echo "$seen"
  ! grep -q "$SITE6" <<<"$seen"
}
check off.forged_packets_dropped forged_packets_dropped
check off.stops stop_client
EXTRA_CLIENT_TOML='data_path = "stream"'
start_client
check off.stream.tunnel_up wait_for 100 tunnel_up
forged_stream_refused() {
  local before after
  forge_address || return 1
  before=$(wc -l <"$STATE_DIR/http6.log")
  refused_fast $SITE6 8080 || return 1
  after=$(wc -l <"$STATE_DIR/http6.log")
  [[ $before -eq $after ]]
}
check off.stream.forged_connection_refused forged_stream_refused
check off.stream.stops stop_client

# --- On, everything through the VPN, as packets.
EXTRA_TUNNEL_TOML="ipv6 = true"
EXTRA_CLIENT_TOML=
# Forwarding makes a machine deaf to its router, which may be where its address comes from.
ns "$NS_S" sysctl -qw net.ipv6.conf.all.forwarding=0 net.ipv6.conf.n0.accept_ra=1 net.ipv6.conf.eth0.accept_ra=0
check on.server_restarts restart_server
check on.server_still_listens_to_its_router bash -c "[[ \$(ip netns exec $NS_S sysctl -n net.ipv6.conf.all.forwarding net.ipv6.conf.n0.accept_ra net.ipv6.conf.eth0.accept_ra | xargs) == '1 2 0' ]]"
start_client
check on.tunnel_up wait_for 100 tunnel_up
check on.client_gets_an_address wait_for 50 has_address6
check on.ipv6_goes_into_the_tunnel wait_for 50 bash -c "ip netns exec $NS_C ip -6 route get 2001:db8:2::1 | grep -q 'dev roommate0'"
check on.own_network_still_reached bash -c "ip netns exec $NS_C ip -6 route get 2001:db8:1::7 | grep -q 'dev eth0'"
check on.site_loads get6 $SITE6
check on.exit_is_the_server grep -q "^$SERVER6 " "$STATE_DIR/http6.log"
check on.ping ns "$NS_C" ping -c3 -i0.2 -W2 $SITE6
check on.udp ns "$NS_C" "$NET_HELPER" udp-probe $SITE6 7 200 1000
check on.ipv4_still_loads fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
no_leak6() {
  local cap=$STATE_DIR/leak6.pcap seen
  ns "$NS_C" timeout 5 tcpdump -n -i eth0 -w "$cap" "ip6 and not dst net ff02::/16" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  get6 $SITE6 || return 1
  ns "$NS_C" ping -c2 -i0.2 -W1 $OTHER6
  ns "$NS_C" curl -s --max-time 1 -o /dev/null "http://[2001:db8:2::1]/"
  wait $dump || true
  seen=$(tcpdump -n -r "$cap" 2>/dev/null)
  echo "$seen"
  [[ -z $seen ]]
}
check on.no_leak no_leak6
check on.no_leak_ipv4 no_leak tcp

closed_places() {
  local rc=0 place
  # The server itself, a machine next to it, and mail delivery.
  for place in "$SERVER6 2223" "$TUNNEL6:a42:1 2223" "$NEIGHBOUR6 8080" "$SITE6 25" \
    "$TUNNEL6:a42:63 8080" "2001:db8::1 80" "64:ff9b::${SERVER_NET_IP} 2222"; do
    if connect6 $place; then
      echo "reached: $place"
      rc=1
    fi
  done
  # They are open to anyone else, or this check proves nothing.
  ns "$NS_N" "$NET_HELPER" connect $SERVER6 2223 || rc=1
  ns "$NS_S" "$NET_HELPER" connect $NEIGHBOUR6 8080 || rc=1
  ns "$NS_S" "$NET_HELPER" connect $SITE6 25 || rc=1
  return $rc
}
check on.closed_places closed_places
# With the server's firewall gone, what the server itself refuses still goes nowhere.
closed_without_firewall() {
  local rc=0
  ns "$NS_S" nft list table inet roommated >"$STATE_DIR/firewall.nft"
  ns "$NS_S" nft delete table inet roommated || return 1
  closed_places || rc=1
  ns "$NS_S" nft -f "$STATE_DIR/firewall.nft" || rc=1
  return $rc
}
check on.closed_places_without_the_firewall closed_without_firewall
check on.site_loads_again get6 $SITE6
foreign_source_dropped() {
  local seen
  ns "$NS_C" ip -6 addr add "$TUNNEL6:a42:63/128" dev roommate0 nodad
  seen=$(seen_on_server ip6 ns "$NS_C" ping -c2 -i0.2 -W1 -I "$TUNNEL6:a42:63" $SITE6)
  ns "$NS_C" ip -6 addr del "$TUNNEL6:a42:63/128" dev roommate0
  echo "$seen"
  [[ -z $seen ]]
}
check on.another_clients_address_dropped foreign_source_dropped
check on.stops stop_client
check on.client_gives_everything_back bash -c "ip netns exec $NS_C ip -6 route get 2001:db8:2::1 | grep -q 'dev eth0' && ! ip netns exec $NS_C ip -6 route show | grep -q 'roommate0\|unreachable'"

# --- On, as streams.
EXTRA_CLIENT_TOML='data_path = "stream"'
start_client
check stream.tunnel_up wait_for 100 tunnel_up
check stream.site_loads wait_for 50 get6 $SITE6
stream_counted() {
  local before
  before=$(stream_count)
  get6 $SITE6 || return 1
  wait_for 50 bash -c "[[ \$(grep -oE ' streams=[0-9]+' '$STATE_DIR/roommated.log' | tail -1 | cut -d= -f2) -gt ${before:-0} ]]"
}
check stream.is_a_stream stream_counted
check stream.closed_port_refused refused_fast $SITE6 81
check stream.neighbour_refused refused_fast $NEIGHBOUR6 8080
check stream.server_itself_refused refused_fast $SERVER6 2223
check stream.server_in_the_tunnel_refused refused_fast $TUNNEL6:a42:1 2223
check stream.mail_port_refused refused_fast $SITE6 25
check stream.udp_still_works ns "$NS_C" "$NET_HELPER" udp-probe $SITE6 7 100 1000
check stream.no_leak no_leak6
check stream.stops stop_client

# --- On, only the chosen services.
EXTRA_SERVER_TOML="[routing]
mode = \"listed\"
catalog = \"$STATE_DIR/catalog.toml\""
check listed.server_restarts restart_server
listed_checks() {
  local way=$1 fake
  check $way.tunnel_up wait_for 100 tunnel_up
  check $way.client_gets_an_address wait_for 50 has_address6
  check $way.other_sites_stay_outside bash -c "ip netns exec $NS_C ip -6 route get $SITE6 | grep -q 'dev eth0'"
  check $way.listed_range_in_the_tunnel wait_for 50 bash -c "ip netns exec $NS_C ip -6 route get $OTHER6 | grep -q 'dev roommate0'"
  check $way.listed_range_loads get6 $OTHER6
  fake=$(ns "$NS_C" "$NET_HELPER" resolve6 six.test $GATEWAY) || true
  check $way.name_gets_a_placeholder bash -c "[[ '$fake' == $FAKE6* ]] || { echo 'got: $fake'; exit 1; }"
  check $way.name_loads get6 "$fake"
  check $way.no_ipv4_for_it bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve six.test $GATEWAY) == rcode=0 ]]"
  check $way.real_address_for_a_listed_range bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve6 listed.test $GATEWAY) == $OTHER6 ]]"
  check $way.unknown_placeholder_refused expect_fail connect6 "${FAKE6}:ffff" 8080
  forged_listed() {
    ns "$NS_C" ip -6 route add $SITE6/128 dev roommate0 || return 1
    local rc=0
    connect6 $SITE6 8080 && rc=1
    ns "$NS_C" ip -6 route del $SITE6/128 dev roommate0
    return $rc
  }
  check $way.site_outside_the_list_refused forged_listed
  check $way.stops stop_client
}
EXTRA_CLIENT_TOML='routing = "listed"'
start_client
listed_checks listed
EXTRA_CLIENT_TOML='routing = "listed"
data_path = "stream"'
start_client
listed_checks listed_stream

# --- On, but the server has no IPv6 (now): clients get IPv4 only, and nothing goes around the tunnel.
ns "$NS_S" ip -6 route del default
EXTRA_SERVER_TOML=
check without.server_restarts restart_server
EXTRA_CLIENT_TOML=
start_client
check without.tunnel_up wait_for 100 tunnel_up
check without.client_gets_no_address no_address6
check without.ipv6_blocked wait_for 50 ipv6_blocked
check without.ipv4_loads fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
check without.stops stop_client
