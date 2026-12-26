source "$HERE/lib.sh"

CATALOG=$STATE_DIR/catalog.toml

write_catalog() {
  cat >"$CATALOG" <<EOF
version = "$1"

[[service]]
id = "svc-site"
name = "Site"
domains = ["site.test"]
prefixes = ["$INTERNET_IP/32"]

[[service]]
id = "svc-two"
name = "Two"
domains = ["two.test"]
prefixes = ["$INTERNET_IP2/32"]

[[service]]
id = "svc-name"
name = "Name"
domains = ["name.test"]
prefixes = []

[[service]]
id = "svc-huge"
name = "Huge"
domains = ["huge.test"]
prefixes = ["64.0.0.0/8"]

[[service]]
id = "svc-off"
name = "Off"
default = false
domains = ["off.test"]
prefixes = ["203.0.113.12/32"]

[[service]]
id = "svc-fetch"
name = "Fetch"
domains = ["fetch.test"]
prefixes = ["203.0.113.13/32"]
asn = [64500]
ranges_url = "https://sources.test:8443/list.txt"
EOF
}

set_services() {
  sed -i '/^services = /d' "$STATE_DIR/roommate.toml"
  sed -i "1i services = [$1]" "$STATE_DIR/roommate.toml"
}

SOURCES=$STATE_DIR/sources
RANGES=$STATE_DIR/ranges.toml

write_sources() {
  mkdir -p "$SOURCES"
  printf '# ranges\n%s\n' "$1" >"$SOURCES/list.txt"
  printf '{"data": {"prefixes": [{"prefix": "%s"}, {"prefix": "2001:db8::/32"}]}}\n' "$2" >"$SOURCES/as64500.json"
}

mkdir -p "$STATE_DIR"
write_catalog 1
write_sources 203.0.113.64/27 203.0.113.192/27

EXTRA_SERVER_TOML="[routing]
mode = \"listed\"
catalog = \"$CATALOG\"
ranges = \"$RANGES\"
ripe_url = \"https://sources.test:8443/as{asn}.json\"
lists_url = \"https://sources.test:8443/lists.yml\"
sources_ca = \"$PKI/ca.crt\""
EXTRA_CLIENT_TOML='routing = "listed"
services = ["svc-two", "svc-name"]'
DNS_ANSWERS="long20000.test=$INTERNET_IP site.test=$INTERNET_IP name.test=$INTERNET_IP two.test=$INTERNET_IP2"
GATEWAY=10.66.0.1
FAKE_RANGE=198.18.0.0/15

ns "$NS_I" ip addr add 192.0.2.53/24 dev dom0
start_bg dns-domestic "$NS_I" "$NET_HELPER" dns 192.0.2.53 site.test=$INTERNET_IP

MAX_RECONNECTS=30
ROUTES_BEFORE=$(route_count)
RESOLV_BEFORE=$(ns "$NS_C" cat /etc/resolv.conf | sha256sum)

start_stack

make_sources_cert() {
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj /CN=sources.test \
    -keyout "$PKI/sources.key" -out "$PKI/sources.csr" >/dev/null 2>&1
  printf 'subjectAltName=DNS:sources.test\nextendedKeyUsage=serverAuth\n' >"$PKI/sources.ext"
  openssl x509 -req -in "$PKI/sources.csr" -CA "$PKI/ca.crt" -CAkey "$PKI/ca.key" -CAcreateserial -days 2 \
    -extfile "$PKI/sources.ext" -out "$PKI/sources.crt" >/dev/null 2>&1
}
make_sources_cert
start_bg https-sources "$NS_N" "$NET_HELPER" https-files $INTERNET_IP 8443 "$SOURCES" "$PKI/sources.crt" "$PKI/sources.key"
wait_for 50 listening "$NS_N" t 8443

list_services() {
  mkdir -p "$STATE_DIR/roommate"
  write_client_config "$STATE_DIR/roommate.toml" "$SECRET"
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$STATE_DIR/roommate.toml" >"$STATE_DIR/services.out"
  cat "$STATE_DIR/services.out"
  [[ $(wc -l <"$STATE_DIR/services.out") -eq 6 ]] && grep -q '^svc-two' "$STATE_DIR/services.out" &&
    grep -qE '^svc-off.*off$' "$STATE_DIR/services.out" && grep -qE '^svc-site.*on$' "$STATE_DIR/services.out"
}
check split.lists_services list_services
check split.services_leaves_no_interface expect_fail ns "$NS_C" ip link show roommate0

give_ipv6
start_client

tunnel_routes() { ns "$NS_C" ip -4 route show dev roommate0 | awk '{print $1}' | grep -v "^10\.66\.\|^$FAKE_RANGE" | sort | tr '\n' ' '; }

routes_are() {
  local want=$1 got
  got=$(tunnel_routes)
  [[ $got == "$want" ]]
}

routes_wait() { wait_for 100 routes_are "$1" || { echo "routes: $(tunnel_routes)"; return 1; }; }

check tunnel.up wait_for 100 tunnel_up
check ipv6.left_alone_in_listed_mode ipv6_direct
check split.routes_exactly_selected routes_wait "$INTERNET_IP2 "
check split.selected_reachable fetch_and_hash "$NS_C" http://$INTERNET_IP2 1m.bin
check split.selected_exit_is_server grep -q "^$SERVER_NET_IP " "$STATE_DIR/http-internet.log"
check dns.system_resolver_is_gateway ns "$NS_C" grep -qx "nameserver $GATEWAY" /etc/resolv.conf
check split.huge_prefix_skipped grep -q 'event=policy_prefix_rejected' "$STATE_DIR/roommated.log"
check dns.fake_range_and_gateway_routed bash -c "ip netns exec $NS_C ip route show dev roommate0 | grep -q '^$FAKE_RANGE' && ip netns exec $NS_C ip route get $GATEWAY | grep -q 'dev roommate0'"

in_fake_range() { "$NET_HELPER" in-prefix "$1" "$FAKE_RANGE"; }

FAKE=
selected_name_fake() {
  FAKE=$(ns "$NS_C" "$NET_HELPER" resolve name.test $GATEWAY) || { echo "$FAKE"; return 1; }
  echo "name.test -> $FAKE"
  in_fake_range "$FAKE"
}
check dns.selected_name_gets_fake_ip selected_name_fake

selected_name_loads() {
  local before
  before=$(wc -l <"$STATE_DIR/http-internet.log")
  fetch_and_hash "$NS_C" http://$FAKE 1m.bin || return 1
  tail -n +$((before + 1)) "$STATE_DIR/http-internet.log" | grep -q "^$SERVER_NET_IP "
}
check dns.selected_name_loads_via_server selected_name_loads
check dns.same_name_same_fake bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve name.test $GATEWAY) == \$0 ]]" "$FAKE"

unselected_via_original() {
  local ip
  ip=$(ns "$NS_C" "$NET_HELPER" resolve site.test) || return 1
  echo "site.test -> $ip"
  [[ $ip == "$INTERNET_IP" ]] && ns "$NS_C" ip route get "$ip" | grep -q 'dev eth0'
}
check dns.unselected_name_via_original_resolver_goes_direct unselected_via_original
check dns.selected_name_via_system_resolver bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve name.test) == $FAKE ]]"
check dns.canary_nxdomain bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve use-application-dns.net) == rcode=3 ]]"

servfail_while_reconnecting() {
  local rc=0 got other
  kill "$(cat "$STATE_DIR/nginx.pid")"
  wait_for 50 bash -c "tail -n 3 $STATE_DIR/roommate.log | grep -q reconnecting" || rc=1
  got=$(ns "$NS_C" "$NET_HELPER" resolve name.test) || true
  other=$(ns "$NS_C" "$NET_HELPER" resolve site.test) || true
  echo "while down: name.test=$got site.test=$other"
  if [[ $TRANSPORT == quic ]]; then
    [[ $got == rcode=2 || $got == "$FAKE" ]] || rc=1
  else
    [[ $got == rcode=2 ]] || rc=1
  fi
  [[ $other == "$INTERNET_IP" ]] || rc=1
  local before
  before=$(grep -c 'event=session_resumed' "$STATE_DIR/roommated.log" || true)
  start_nginx
  wait_for 150 bash -c "[[ \$(grep -c 'event=session_resumed' $STATE_DIR/roommated.log) -gt $before ]]" || rc=1
  wait_for 50 bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve name.test) == $FAKE ]]" || rc=1
  return $rc
}
check dns.servfail_for_selected_while_reconnecting servfail_while_reconnecting

no_selected_leak() {
  echo "domestic resolver saw: $(sort -u "$STATE_DIR/dns-domestic.log" | tr '\n' ' ')"
  grep -q '^site\.test$' "$STATE_DIR/dns-domestic.log" && ! grep -qE '(^|\.)name\.test$' "$STATE_DIR/dns-domestic.log"
}
check dns.no_selected_name_at_original_resolver no_selected_leak
check dns.unknown_fake_refused refused_fast 198.18.200.200 80

# An app remembers an address from before the server restarted: it fails at once, and never reaches another
# site. In stream mode too.
restart_server() {
  kill -TERM "$(cat "$STATE_DIR/roommated.pid")"
  wait_for 50 bash -c "! kill -0 $(cat "$STATE_DIR/roommated.pid") 2>/dev/null" || return 1
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
  wait_for 150 bash -c "ip netns exec $NS_C $NET_HELPER resolve two.test >/dev/null"
}
remembered_fake_refused() {
  local before after
  before=$(ns "$NS_C" "$NET_HELPER" resolve name.test) || return 1
  fetch_and_hash "$NS_C" "http://$before" 1m.bin || return 1
  restart_server || return 1
  refused_fast "$before" 80 || return 1
  after=$(ns "$NS_C" "$NET_HELPER" resolve name.test) || return 1
  echo "before=$before after=$after"
  [[ $before != "$after" ]] && fetch_and_hash "$NS_C" "http://$after" 1m.bin
}
check dns.fake_from_before_a_restart_refused remembered_fake_refused

unselected_goes_direct() {
  local cap=$STATE_DIR/direct.pcap
  ns "$NS_C" ip route get $INTERNET_IP | grep -q 'dev eth0' || return 1
  ns "$NS_C" timeout 5 tcpdump -n -i eth0 -w "$cap" "host $INTERNET_IP" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  ns "$NS_C" curl -fsS --max-time 2 -o /dev/null http://$INTERNET_IP/1k.bin && return 1
  wait $dump || true
  [[ $(tcpdump -n -r "$cap" 2>/dev/null | wc -l) -gt 0 ]]
}
check split.unselected_goes_direct unselected_goes_direct

domestic_direct() {
  ns "$NS_C" ip route get $DOMESTIC_IP | grep -q 'dev eth0' && fetch_and_hash "$NS_C" http://$DOMESTIC_IP 1m.bin
}
check split.domestic_direct domestic_direct

forged_dropped() {
  local dst=$1 cap=$STATE_DIR/forged.pcap seen rc=0
  ns "$NS_S" timeout 6 tcpdump -n -i roommated0 -w "$cap" "host $dst" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  ns "$NS_C" ip route add $dst/32 dev roommate0
  ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://$dst/1k.bin && rc=1
  ns "$NS_C" ip route del $dst/32 dev roommate0
  wait $dump || true
  seen=$(tcpdump -n -r "$cap" 2>/dev/null | wc -l)
  echo "seen_on_server=$seen"
  [[ $rc -eq 0 && $seen -eq 0 ]]
}
check split.forged_route_dropped_by_server forged_dropped $INTERNET_IP

connecting_count() { grep -c 'connecting' "$STATE_DIR/roommate.log" || true; }

reselect_live() {
  local before
  before=$(connecting_count)
  set_services '"svc-two", "svc-site", "svc-name"'
  kill -HUP "$(cat "$STATE_DIR/roommate.pid")"
  routes_wait "203.0.113.10/31 " || return 1
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin || return 1
  echo "connecting before=$before after=$(connecting_count)"
  [[ $(connecting_count) -eq $before ]]
}
check split.reselect_without_reconnect reselect_live
check dns.name_inside_selected_prefix_gets_real_ip bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve name.test $GATEWAY) == $INTERNET_IP ]]"

catalog_count() { grep -c ':[0-9][0-9] catalog ' "$STATE_DIR/roommate.log" || true; }

catalog_reload() {
  local before conn
  before=$(catalog_count)
  conn=$(connecting_count)
  write_catalog 2
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" reload || return 1
  wait_for 50 bash -c "[[ \$(grep -c ':[0-9][0-9] catalog ' $STATE_DIR/roommate.log) -gt $before ]]" || return 1
  routes_wait "203.0.113.10/31 " || return 1
  echo "connecting before=$conn after=$(connecting_count)"
  [[ $(connecting_count) -eq $conn ]]
}
check split.catalog_update_without_reconnect_via_reload_command catalog_reload

refresh() { ns "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog refresh "$@" >>"$STATE_DIR/refresh.log" 2>&1; }
ranges_has() { grep -q "\"$1\"" "$RANGES"; }

refresh_writes() {
  catalog_count >"$STATE_DIR/catalog-before-refresh"
  refresh || { cat "$STATE_DIR/refresh.log"; return 1; }
  grep -q 'ranges saved; applied' "$STATE_DIR/refresh.log" || { cat "$STATE_DIR/refresh.log"; return 1; }
  cat "$RANGES"
  ranges_has 203.0.113.64/27 && ranges_has 203.0.113.192/27 && ! grep -q 'svc-site\|2001:db8' "$RANGES"
}
check catalog.refresh_fetches_url_and_asn refresh_writes

# The refresh applied the ranges itself; the client gets the new catalog without a reload.
refreshed_reach_client() {
  local before
  before=$(cat "$STATE_DIR/catalog-before-refresh")
  wait_for 50 bash -c "[[ \$(grep -c ':[0-9][0-9] catalog ' $STATE_DIR/roommate.log) -gt $before ]]" || return 1
  set_services '"svc-fetch"'
  kill -HUP "$(cat "$STATE_DIR/roommate.pid")"
  routes_wait "203.0.113.13 203.0.113.192/27 203.0.113.64/27 "
}
check catalog.refreshed_and_manual_ranges_reach_client refreshed_reach_client

big_change_held() {
  write_sources 203.0.113.128/27 203.0.113.224/27
  refresh
  local rc=$?
  echo "rc=$rc"
  [[ $rc -eq 4 ]] && grep -q 'held back' "$STATE_DIR/refresh.log" && ranges_has 203.0.113.64/27 && ! ranges_has 203.0.113.128/27
}
check catalog.big_change_held_back big_change_held

accept_change() {
  refresh --accept || return 1
  ranges_has 203.0.113.128/27 && ranges_has 203.0.113.224/27 && ! ranges_has 203.0.113.64/27
}
check catalog.accept_takes_change accept_change

failed_keeps() {
  rm -f "$SOURCES/list.txt"
  refresh
  local rc=$?
  echo "rc=$rc"
  [[ $rc -eq 4 ]] && grep -q 'keeping the previous' "$STATE_DIR/refresh.log" && ranges_has 203.0.113.128/27
}
check catalog.failed_fetch_keeps_last_good failed_keeps

untrusted_refused() {
  sed -i '/^sources_ca/d' "$STATE_DIR/roommated.toml"
  write_sources 203.0.113.128/27 203.0.113.224/27
  refresh
  local rc=$?
  write_server_config
  echo "rc=$rc"
  [[ $rc -eq 4 ]] && grep -q 'not trusted' "$STATE_DIR/refresh.log" && ranges_has 203.0.113.128/27
}
check catalog.untrusted_source_refused untrusted_refused

added_reaches_client() {
  local before
  before=$(catalog_count)
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog add "Added app" https://www.added.test/x 203.0.113.14 || return 1
  wait_for 50 bash -c "[[ \$(grep -c ':[0-9][0-9] catalog ' $STATE_DIR/roommate.log) -gt $before ]]" || return 1
  set_services '"added-app"'
  kill -HUP "$(cat "$STATE_DIR/roommate.pid")"
  routes_wait "203.0.113.14 " || return 1
  write_catalog 2  # the checks below count on the services in it
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" reload
}
check catalog.added_service_reaches_client added_reaches_client

community_sites() { "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog list --json | jq -c '.services[] | select(.id == "listed-app") | .domains'; }

# The sites of a followed list change with it, but not when most of them are gone.
follows_community_list() {
  local rc=0
  write_sources 203.0.113.128/27 203.0.113.224/27
  printf '  - name: "app"\n      - "domain:one.test"\n      - "domain:three.test"\n' >"$SOURCES/lists.yml"
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog add "Listed app" one.test --list app || return 1
  refresh || rc=1
  [[ $(community_sites) == '["one.test","three.test"]' ]] || rc=1
  printf '  - name: "app"\n      - "domain:other.test"\n' >"$SOURCES/lists.yml"
  refresh && rc=1
  [[ $(community_sites) == '["one.test","three.test"]' ]] || rc=1
  rm "$SOURCES/lists.yml"
  refresh && rc=1
  [[ $(community_sites) == '["one.test","three.test"]' ]] || rc=1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog remove listed-app || rc=1
  grep -q 'one\.test' "$CATALOG" "$RANGES" && rc=1
  community_sites
  tail -5 "$STATE_DIR/refresh.log"
  return $rc
}
check catalog.follows_community_list follows_community_list

switched_count() { grep -c 'event=transport_switched' "$STATE_DIR/roommated.log" || true; }

# 20,000 sites and 7,000 separate addresses: both messages to the client are longer than 64 KB. Nothing may
# disconnect: neither the client nor its QUIC connection.
long_list_reaches_client() {
  local conn switched site rc=0
  conn=$(connecting_count)
  switched=$(switched_count)
  { seq -f "long%.0f.test" 1 20000; for i in $(seq 0 6999); do echo "100.64.$((i / 128)).$((i % 128 * 2))"; done; } |
    "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog add "Long list" - || return 1
  set_services '"long-list"'
  kill -HUP "$(cat "$STATE_DIR/roommate.pid")"
  wait_for 150 bash -c "[[ \$(ip netns exec $NS_C ip -4 route show dev roommate0 | grep -c '^100\.64\.') -eq 7000 ]]" || rc=1
  site=$(ns "$NS_C" "$NET_HELPER" resolve long20000.test $GATEWAY) || true
  in_fake_range "$site" || rc=1
  echo "long20000.test=$site routes=$(ns "$NS_C" ip -4 route show dev roommate0 | grep -c '^100\.64\.') connecting=$conn/$(connecting_count) switched=$switched/$(switched_count)"
  [[ $(connecting_count) -eq $conn && $(switched_count) -eq $switched ]] || rc=1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" catalog remove long-list || rc=1
  return $rc
}
check catalog.long_list_reaches_client long_list_reaches_client

huge_not_routed() {
  set_services '"svc-two", "svc-huge"'
  kill -HUP "$(cat "$STATE_DIR/roommate.pid")"
  routes_wait "$INTERNET_IP2 "
}
check split.huge_never_routed huge_not_routed
check split.forged_domestic_dropped_by_server forged_dropped $DOMESTIC_IP
check split.domestic_still_direct domestic_direct

check dns.deselected_fake_dropped expect_fail ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://$FAKE/1k.bin

# From Wi-Fi to mobile data: another way out, and the new network writes its own resolver into resolv.conf,
# as DHCP does. The old resolver is out of reach there.
new_network() {
  local dev=$1 gw=$2 other=$3 resolver=$4 before
  before=$(grep -c 'event=session_resumed' "$STATE_DIR/roommated.log" || true)
  printf 'nameserver %s\n' "$resolver" >"/etc/netns/$NS_C/resolv.conf"
  ns "$NS_C" ip link set "$dev" up
  ns "$NS_C" ip route replace default via "$gw" dev "$dev"
  ns "$NS_C" ip link set "$other" down
  wait_for 150 bash -c "[[ \$(grep -c 'event=session_resumed' $STATE_DIR/roommated.log) -gt $before ]]"
}
names_after_moving() {
  local rc=0 site two
  ns "$NS_I" ip addr add 10.200.3.53/32 dev dom0
  start_bg dns-mobile "$NS_I" "$NET_HELPER" dns 10.200.3.53 site.test=$INTERNET_IP two.test=$INTERNET_IP2
  ns "$NS_I" ip addr del 192.0.2.53/24 dev dom0
  new_network eth1 $ISP_CLIENT_IP2 eth0 10.200.3.53 || rc=1
  # Asked the way every program does, through resolv.conf.
  site=$(ns "$NS_C" "$NET_HELPER" resolve site.test) || true
  two=$(ns "$NS_C" "$NET_HELPER" resolve two.test) || true
  echo "resolv.conf: $(ns "$NS_C" cat /etc/resolv.conf); site.test=$site two.test=$two; new resolver saw: $(sort -u "$STATE_DIR/dns-mobile.log" | tr '\n' ' ')"
  [[ $site == "$INTERNET_IP" && $two == "$INTERNET_IP2" ]] || rc=1
  grep -q '^site\.test$' "$STATE_DIR/dns-mobile.log" && ! grep -q '^two\.test$' "$STATE_DIR/dns-mobile.log" || rc=1
  return $rc
}
check dns.new_network_new_resolver names_after_moving
ns "$NS_I" ip addr add 192.0.2.53/24 dev dom0
check dns.back_to_the_first_network new_network eth0 $ISP_CLIENT_IP eth1 192.0.2.53
ns "$NS_C" ip link set eth1 up

selection_not_stored() {
  local hits=0
  grep -qE "svc-(two|site|name)|name\.test|site\.test" "$STATE_DIR/roommated.log" && { echo "roommated.log"; hits=1; }
  grep -rlsI --exclude-dir=vpne2e-big 'svc-two' /tmp /var/tmp /var/lib && hits=1
  [[ $hits -eq 0 ]]
}
check split.selection_not_stored selection_not_stored

# A restarted server knows no sessions: the client gets a new one, with the same address. The app says
# "connecting", and the system does not use the tunnel's DNS, until the client says that it is connected.
connected_after_server_restart() {
  local before
  before=$(grep -c ' connected ' "$STATE_DIR/roommate.log")
  kill "$(cat "$STATE_DIR/roommated.pid")"
  wait_for 50 bash -c "! ip netns exec $NS_S ip link show roommated0" || return 1
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  wait_for 50 ns "$NS_S" ip link show roommated0 || return 1
  ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
  wait_for 150 bash -c "[[ \$(grep -c ' connected ' $STATE_DIR/roommate.log) -gt $before ]]" || { tail -5 "$STATE_DIR/roommate.log"; return 1; }
}
check client.connected_after_server_restart connected_after_server_restart

stop_client() {
  kill -TERM "$(cat "$STATE_DIR/roommate.pid")"
  wait_for 50 bash -c "! kill -0 $(cat "$STATE_DIR/roommate.pid") 2>/dev/null"
}
check client.stops_on_sigterm stop_client
check client.restores_routes bash -c "[[ \$(ip netns exec $NS_C ip route show | wc -l) -eq $ROUTES_BEFORE ]]"
check client.removes_interface expect_fail ns "$NS_C" ip link show roommate0
check client.restores_dns bash -c "[[ \"\$(ip netns exec $NS_C cat /etc/resolv.conf | sha256sum)\" == \"$RESOLV_BEFORE\" ]]"
check dns.no_selected_name_at_original_resolver_overall no_selected_leak

EXTRA_CLIENT_TOML="$EXTRA_CLIENT_TOML
dns = \"keep\""
start_client
check keep.tunnel_up wait_for 100 tunnel_up
check keep.resolver_untouched bash -c "[[ \"\$(ip netns exec $NS_C cat /etc/resolv.conf | sha256sum)\" == \"$RESOLV_BEFORE\" ]]"
check keep.server_refuses_unselected_name bash -c "[[ \$(ip netns exec $NS_C $NET_HELPER resolve site.test $GATEWAY) == rcode=5 ]]"
server_maps_selected_name() { in_fake_range "$(ns "$NS_C" "$NET_HELPER" resolve name.test $GATEWAY)"; }
check keep.server_maps_selected_name server_maps_selected_name
check keep.stops stop_client

EXTRA_CLIENT_TOML='routing = "listed"'
kill -HUP "$(cat "$STATE_DIR/roommated.pid")"
start_client
check default.tunnel_up wait_for 100 tunnel_up
check default.selects_marked_services_only routes_wait "203.0.113.10/31 203.0.113.128/27 203.0.113.13 203.0.113.224/27 "
check default.stops stop_client

selected_name_over_a_stream() {
  local ip
  ip=$(ns "$NS_C" "$NET_HELPER" resolve name.test) && in_fake_range "$ip" && fetch_and_hash "$NS_C" "http://$ip" 1m.bin &&
    grep -qE 'event=server_stats.* streams=[1-9]' "$STATE_DIR/roommated.log"
}
EXTRA_CLIENT_TOML='routing = "listed"
services = ["svc-two", "svc-name"]
data_path = "stream"'
start_client
check stream.tunnel_up wait_for 100 tunnel_up
check stream.selected_name_loads wait_for 50 selected_name_over_a_stream
check stream.unknown_fake_refused refused_fast 198.18.200.200 80
check stream.fake_from_before_a_restart_refused remembered_fake_refused
check stream.stops stop_client
