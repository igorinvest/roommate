source "$HERE/lib.sh"

# The background service of the Linux app, told what to do only through its socket.
SERVICE=$BUILD/apps/roommate-service/roommate-service
SERVICE_RUN=$STATE_DIR/app-run
SERVICE_DATA=$STATE_DIR/app-data
SAID=$STATE_DIR/app-said.log

start_service() {
  rm -f "$SERVICE_RUN/service.sock"  # one that was killed leaves it
  start_bg service "$NS_C" "$SERVICE" --run-dir "$SERVICE_RUN" --data-dir "$SERVICE_DATA"
  wait_for 50 test -S "$SERVICE_RUN/service.sock"
}
stop_service() {
  local pid
  pid=$(cat "$STATE_DIR/service.pid")
  kill -"${1:-TERM}" "$pid"
  wait_for 50 bash -c "! kill -0 $pid 2>/dev/null"
}
# Sends one request; prints everything that comes back.
tell() { printf '%s\n' "$1" | timeout 10 nc -NU "$SERVICE_RUN/service.sock" | tee -a "$SAID"; }
accepted() { tell "$1" | tee /dev/stderr | grep -q '"ok":true'; }
refused() { tell "$1" | tee /dev/stderr | grep -q '"ok":false'; }
state() { tell '{"id":1,"request":"watch"}' | grep '"event":"state"' | jq -r ".state.$1"; }
state_is() { [[ $(state "$1") == "$2" ]]; }
import_request() { jq -cn --rawfile p "$1" '{id: 1, request: "import", profile: $p}'; }
as_nobody() {
  printf '%s\n' "$1" | timeout 10 setpriv --reuid=nobody --regid=nogroup --clear-groups nc -NU "$SERVICE_RUN/service.sock"
}
network_as_before() {
  local routes
  routes=$(ns "$NS_C" ip route show)
  echo "$routes"
  ns "$NS_C" cat /etc/resolv.conf
  ! ns "$NS_C" ip link show roommate0 && [[ $(wc -l <<<"$routes") -eq $ROUTES_BEFORE ]] &&
    [[ $(ns "$NS_C" cat /etc/resolv.conf | sha256sum) == "$RESOLV_BEFORE" ]]
}

ROUTES_BEFORE=$(route_count)
RESOLV_BEFORE=$(ns "$NS_C" cat /etc/resolv.conf | sha256sum)
cat >"$STATE_DIR/catalog.toml" <<TOML
version = "1"
[[service]]
id = "one"
name = "One"
domains = ["one.test"]
prefixes = ["$INTERNET_IP/32"]
[[service]]
id = "two"
name = "Two"
default = false
domains = ["two.test"]
prefixes = ["$INTERNET_IP2/32"]
TOML
EXTRA_SERVER_TOML="[routing]
mode = \"listed\"
catalog = \"$STATE_DIR/catalog.toml\""
# The server does TLS itself and has a domain: then it can say how to reach it.
DIRECT_TLS=1
echo "$SERVER_IP $SNI" >"/etc/netns/$NS_C/hosts"
start_stack
"$ROOMMATED" -c "$STATE_DIR/roommated.toml" user config e2e --server "$SERVER_IP" >"$STATE_DIR/app.toml"

# --- Who may do what
check app.service_starts start_service
check app.no_profile_yet state_is phase no-profile
another_user_refused() {
  local r out
  chmod 755 "$STATE_DIR"
  for r in '{"id":1,"request":"watch"}' '{"id":1,"request":"connect"}' '{"id":1,"request":"log"}' "$(import_request "$STATE_DIR/app.toml")"; do
    out=$(as_nobody "$r")
    echo "$out"
    grep -q '"ok":false' <<<"$out" && ! grep -q '"event"' <<<"$out" || return 1
  done
  state_is phase no-profile
}
check app.another_user_refused another_user_refused
check app.connect_without_profile_refused refused '{"id":1,"request":"connect"}'
check app.bad_link_refused refused '{"id":1,"request":"import","profile":"roommate://import/AAAA"}'
check app.made_up_ticket_refused refused '{"id":1,"request":"confirm","ticket":"00000000000000000000000000000000"}'
too_long_closes() {
  [[ -z $(head -c 3000000 /dev/zero | tr '\0' a | timeout 10 nc -NU "$SERVICE_RUN/service.sock" || true) ]] && state_is phase no-profile
}
check app.endless_line_cut_off too_long_closes

# --- A profile, and what the server offers
check app.import accepted "$(import_request "$STATE_DIR/app.toml")"
check app.ready state_is phase disconnected
check app.ask accepted '{"id":1,"request":"ask"}'
check app.server_told wait_for 50 state_is told true
check app.ask_leaves_the_network network_as_before
services_are() { [[ $(tell '{"id":1,"request":"watch"}' | grep '"event":"services"' | jq -c '[.services[] | [.id, .on]]') == "$1" ]]; }
check app.services_listed services_are '[["one",true],["two",false]]'

# --- On, and changes while it is on
reaches() { fetch_and_hash "$NS_C" "http://$1" 1m.bin; }
check app.connect accepted '{"id":1,"request":"connect"}'
check app.connected wait_for 100 state_is phase connected
check app.chosen_service_loads wait_for 25 reaches $INTERNET_IP
check app.other_service_stays_outside expect_fail ns "$NS_C" curl -fsS --max-time 2 -o /dev/null http://$INTERNET_IP2/1k.bin
check app.choose_service accepted '{"id":1,"request":"select","services":["two"],"on":true}'
check app.new_service_loads wait_for 25 reaches $INTERNET_IP2
check app.last_services_stay refused '{"id":1,"request":"select","services":["one","two"],"on":false}'
check app.change_path accepted '{"id":1,"request":"set","path":"tunnel"}'
check app.reconnects_with_it wait_for 100 state_is phase connected
check app.path_is_kept state_is path tunnel
check app.still_loads wait_for 25 reaches $INTERNET_IP2
check app.way_not_offered_refused refused '{"id":1,"request":"set","way":"reality"}'
second_client_refused() {
  (umask 077; { echo "state_file = \"$SERVICE_RUN/state\""; cat "$STATE_DIR/app.toml"; } >"$STATE_DIR/second.toml")
  ns "$NS_C" "$ROOMMATE" cleanup -c "$STATE_DIR/second.toml" >"$STATE_DIR/second.log" 2>&1 && return 1
  grep 'another roommate client' "$STATE_DIR/second.log"
}
check app.second_client_refused second_client_refused
server_restart_survived() {
  kill -TERM "$(cat "$STATE_DIR/roommated.pid")"
  wait_for 50 state_is phase reconnecting || return 1
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  wait_for 50 ns "$NS_S" ip link show roommated0 || return 1
  ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
  wait_for 100 state_is phase connected && wait_for 25 reaches $INTERNET_IP
}
check app.server_restart_survived server_restart_survived

# --- A second server, which nobody answers for
id_of() { state servers | jq -r ".[$1].id"; }
about() { jq -cn --arg s "$(id_of "$2")" --arg r "$1" "{id: 1, request: \$r, server: \$s} + ${3:-{\}}"; }
sed '/^port = /d; s/^server = .*/&\nport = 9/' "$STATE_DIR/app.toml" >"$STATE_DIR/app2.toml"
servers_are() { [[ $(state servers | jq -c "[.[] | .$1]") == "$2" ]]; }
check app.add_second_server accepted "$(import_request "$STATE_DIR/app2.toml")"
check app.two_servers servers_are on '[true,true]'
check app.connected_to_the_first wait_for 150 state_is phase connected
check app.first_server_loads wait_for 25 reaches $INTERNET_IP
check app.second_server_is_lost wait_for 150 servers_are lost '[false,true]'
check app.no_problem_while_one_works state_is problem ""
check app.move_it_up accepted "$(about arrange 1 '{by: -1}')"
check app.moved servers_are lost '[true,false]'
check app.loads_after_moving wait_for 25 reaches $INTERNET_IP2
check app.turn_off_the_working_one accepted "$(about use 1 '{on: false}')"
check app.last_server_stays_on refused "$(about use 0 '{on: false}')"
check app.turn_it_on_again accepted "$(about use 1 '{on: true}')"
check app.remove_the_lost_one accepted "$(about remove_profile 0)"
check app.one_server_again servers_are on '[true]'
check app.connected_to_it wait_for 150 state_is phase connected
check app.it_loads wait_for 25 reaches $INTERNET_IP

# --- After a crash, and with the computer
check app.start_with_computer accepted '{"id":1,"request":"set","start_with_computer":true}'
check app.killed stop_service KILL
check app.starts_again start_service
check app.connects_by_itself wait_for 100 state_is phase connected
check app.loads_after_the_crash wait_for 25 reaches $INTERNET_IP
check app.disconnect accepted '{"id":1,"request":"disconnect"}'
check app.network_given_back wait_for 50 network_as_before
check app.stops stop_service
late_network() {
  ns "$NS_C" ip link set eth0 down
  start_service || return 1
  sleep 5
  state_is phase connecting || return 1
  ns "$NS_C" ip link set eth0 up
  ns "$NS_C" ip route replace default via $ISP_CLIENT_IP
  wait_for 100 state_is phase connected && wait_for 25 reaches $INTERNET_IP
}
check app.connects_when_the_network_comes late_network
crash_then_off() {
  stop_service KILL
  jq '.start_with_computer = false' "$SERVICE_DATA/profile.json" >"$STATE_DIR/p.json" && cp "$STATE_DIR/p.json" "$SERVICE_DATA/profile.json"
  start_service && network_as_before && state_is phase disconnected
}
check app.crash_leaves_nothing_behind crash_then_off

# --- The end of an account
access_removed() {
  accepted '{"id":1,"request":"connect"}' && wait_for 100 state_is phase connected || return 1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user add other --server $SERVER_IP >/dev/null 2>&1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user remove e2e || return 1
  wait_for 100 state_is ended_login true && state_is phase disconnected && wait_for 50 network_as_before
}
check app.removed_user_is_told access_removed
check app.remove_profile accepted "$(about remove_profile 0)"
check app.profile_gone bash -c "[[ ! -e '$SERVICE_DATA/profile.json' ]]"
secret_never_said() { [[ -s $SAID ]] && ! grep -qF -e "$SECRET" -e "$TOKEN" "$SAID" "$STATE_DIR/service.log"; }
check app.secret_never_said secret_never_said
check app.stops_at_the_end stop_service
