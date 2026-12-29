# One client of several servers at once. Each server is a machine of its own with the same addresses inside, and is
# reached in another way: 1 REALITY, 2 WebSocket with a certificate of its own, 3 WebSocket behind nginx, 4 like 2,
# and carries everything. The website tells them apart by the address a request comes from.
source "$HERE/lib.sh"

SHORT_ID=a1b2c3d4e5f60718
KEYS=$("$ROOMMATED" --reality-keygen)
PRIV=$(sed -n 's/^private_key = "\(.*\)"$/\1/p' <<<"$KEYS")
PUB=$(sed -n 's/^public_key = "\(.*\)"$/\1/p' <<<"$KEYS")
ORDER=$STATE_DIR/order
LOG=$STATE_DIR/roommate.log

make_pki
make_cover

ns_of() { echo "$P-s$1"; }

add_machine() {
  local n
  n=$(ns_of "$1")
  ip netns add "$n"
  ns "$n" ip link set lo up
  link "$NS_I" "s$1" "$n" eth0
  link "$n" n0 "$NS_N" "e$1"
  ns "$NS_I" ip addr add "198.51.10$1.1/24" dev "s$1"
  ns "$n" ip addr add "198.51.10$1.10/24" dev eth0
  ns "$n" ip route add default via "198.51.10$1.1"
  ns "$NS_N" ip addr add "100.100.$1.1/24" dev "e$1"
  ns "$n" ip addr add "100.100.$1.2/24" dev n0
  ns "$n" ip route add 203.0.113.0/24 via "100.100.$1.1"
  ns "$n" sysctl -qw net.ipv4.ip_forward=1
}

service() { printf '[[service]]\nid = "%s"\nname = "%s"\ndomains = [%s]\nprefixes = [%s]\n' "$1" "$1" "$2" "${3:-}"; }

# with SERVER COMMAND...: the helpers of lib.sh for that server.
with() {
  local i=$1
  shift
  NS_S=$(ns_of "$i") SERVER_IP=198.51.10$i.10 STATE_DIR=$STATE_DIR/$i DIRECT_TLS=$([[ $i == [24] ]] && echo 1 || echo 0) \
    EXTRA_SERVER_TOML=${SERVER_TOML[$i]} CLIENT_SNI=$COVER CLIENT_REALITY=$([[ $i == 1 ]] && echo "$REALITY_KEYS") "$@"
}

REALITY_KEYS="public_key = \"$PUB\"
short_id = \"$SHORT_ID\"
shaping = \"reality\""
declare -A SERVER_TOML
for i in 1 2 3; do
  SERVER_TOML[$i]="[routing]
mode = \"listed\"
catalog = \"$STATE_DIR/$i/catalog.toml\""
done
SERVER_TOML[1]+="
[reality]
listen = \"198.51.101.10:443\"
target = \"$COVER_IP:443\"
server_names = [\"$COVER\"]
private_key = \"$PRIV\"
short_ids = [\"$SHORT_ID\"]
shaping = \"reality\""
SERVER_TOML[4]='[routing]
mode = "full"'

run_server() {
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
}
start_server() { with "$1" run_server; }
stop_server() {
  local pid
  pid=$(cat "$STATE_DIR/$1/roommated.pid")
  kill -TERM "$pid"
  wait_for 50 bash -c "! kill -0 $pid 2>/dev/null"
}

for i in 1 2 3 4; do
  add_machine $i
  mkdir -p "$STATE_DIR/$i"
  with $i write_server_config
done
{ echo 'version = "1"'; service video '"video.test"'; service chat '"chat.test"'; } >"$STATE_DIR/1/catalog.toml"
{ echo 'version = "1"'; service chat '"chat.test"'; service wiki '"wiki.test"' "\"$INTERNET_IP2/32\""; } >"$STATE_DIR/2/catalog.toml"
{ echo 'version = "1"'; service bank '"bank.test"' "\"$INTERNET_IP2/32\""; } >"$STATE_DIR/3/catalog.toml"

SITES="video.test=$INTERNET_IP chat.test=$INTERNET_IP wiki.test=$INTERNET_IP bank.test=$INTERNET_IP other.test=$INTERNET_IP"
start_bg http-dns "$NS_N" "$NET_HELPER" dns $RESOLVER_IP $SITES
start_bg udp-echo "$NS_N" "$NET_HELPER" udp-echo $INTERNET_IP 7
start_bg udp-echo2 "$NS_N" "$NET_HELPER" udp-echo $INTERNET_IP2 7
ns "$NS_I" ip addr add 192.0.2.53/24 dev dom0
start_bg dns-domestic "$NS_I" "$NET_HELPER" dns 192.0.2.53 domestic.test=$DOMESTIC_IP $SITES
with 3 start_nginx
for i in 1 2 3 4; do start_server $i; done
for i in 1 2 4; do wait_for 50 listening "$(ns_of $i)" t 443; done
wait_for 50 listening "$(ns_of 3)" t 8080

ROUTES_BEFORE=$(route_count)
RESOLV_BEFORE=$(ns "$NS_C" cat /etc/resolv.conf | sha256sum)

# connect packet|stream SERVER...: numbers in the order file are places in this list, from 0.
connect() {
  local i args=()
  EXTRA_CLIENT_TOML="routing = \"listed\"
data_path = \"$1\""
  shift
  for i in "$@"; do
    mkdir -p "$STATE_DIR/$i/roommate"
    with "$i" write_client_config "$STATE_DIR/$i/client.toml" "$SECRET"
    args+=(-c "$STATE_DIR/$i/client.toml")
  done
  seq -s' ' 0 $(($# - 1)) >"$ORDER"
  start_bg roommate "$NS_C" "$ROOMMATE" up "${args[@]}" --order "$ORDER" -v
}
order() {
  echo "$*" >"$ORDER"
  kill -HUP "$(cat "$STATE_DIR/roommate.pid")"
  sleep 0.3
}
# The last thing the client said about the server at this place.
state_is() { [[ $(grep -oE "server $1: (connecting|connected|reconnecting [0-9]+|stopped)" "$LOG" | tail -1) == "server $1: $2"* ]]; }
is_up() { wait_for 150 state_is "$1" connected; }
is_down() { wait_for 150 bash -c "grep -oE 'server $1: [a-z]+ [0-9]+' '$LOG' | tail -1 | grep -qE 'reconnecting ([2-9]|[0-9]{2,})$'"; }
all_up() {
  local i
  for i in "$@"; do is_up "$i" || { echo "server $i: $(grep "server $i:" "$LOG" | tail -1)"; return 1; }; done
}

address() { if [[ $1 == *.test ]]; then ns "$NS_C" "$NET_HELPER" resolve "$1"; else echo "$1"; fi; }
load() {
  local a
  a=$(address "$1") && fetch_and_hash "$NS_C" "http://$a" "$2" || { echo "$1 ($a): no download"; return 1; }
}
# goes SITE SERVER: a download from the site arrives whole, by way of that server.
goes() {
  local before from
  before=$(wc -l <"$STATE_DIR/http-internet.log")
  load "$1" 1m.bin || return 1
  from=$(tail -n +$((before + 1)) "$STATE_DIR/http-internet.log" | cut -d' ' -f1 | sort -u)
  echo "$1 by way of $from"
  [[ $from == "100.100.$2.2" ]]
}
fails() { [[ $(ns "$NS_C" "$NET_HELPER" resolve "$1") == rcode=2 ]]; }
direct() { load domestic.test 1m.bin; }

each_at_its_server() { goes video.test 1 && goes chat.test 1 && goes wiki.test 2 && goes bank.test 3 && goes $INTERNET_IP2 2; }

# The servers give out the same addresses, so this would mix them up if anything did.
all_at_once() {
  local site pids=() rc=0
  for site in video.test wiki.test bank.test chat.test $INTERNET_IP2; do
    load $site 8m.bin &
    pids+=($!)
  done
  for i in "${pids[@]}"; do wait "$i" || rc=1; done
  return $rc
}

udp_and_ping() {
  local site
  site=$(address bank.test) &&
    ns "$NS_C" "$NET_HELPER" udp-probe "$site" 7 50 900 &&
    ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP2 7 50 900 &&
    ns "$NS_C" ping -c2 -i0.2 -W2 "$site" && ns "$NS_C" ping -c2 -i0.2 -W2 $INTERNET_IP2
}
# The website's "port unreachable" quotes the packet it is about; the system hands it on only when that is right. Not
# for a name: the servers do not pass such errors on for the addresses they give out.
icmp_errors_arrive() {
  local got
  got=$(ns "$NS_C" bash -c "exec 3<>/dev/udp/$INTERNET_IP2/9; echo a >&3; sleep 0.5; echo b >&3" 2>&1)
  echo "$got"
  [[ $got == *"Connection refused"* ]]
}

order_changes() {
  local rc=0 slow chat
  chat=$(address chat.test) || return 1
  ns "$NS_C" curl -fsS --max-time 30 --limit-rate 3M "http://$chat/8m.bin" >"$STATE_DIR/slow.bin" &
  slow=$!
  sleep 0.7
  order 1 0 2
  goes chat.test 2 || rc=1
  goes video.test 1 || rc=1
  wait $slow || { echo "the open download broke off"; rc=1; }
  cmp "$STATE_DIR/slow.bin" "$WWW/8m.bin" || rc=1
  order 2 0 1
  goes $INTERNET_IP2 3 || rc=1
  order 0 1 2
  goes chat.test 1 || rc=1
  return $rc
}

taken_over() {
  local rc=0 video
  video=$(address video.test) || return 1
  order 0 1- 2
  stop_server 1
  is_down 0 || rc=1
  fails chat.test || { echo "taken over by one that may not"; rc=1; }
  order 0 1 2
  goes chat.test 2 || rc=1
  fails video.test || { echo "video.test did not fail"; rc=1; }
  refused_fast "$video" 80 || rc=1
  goes bank.test 3 || rc=1
  direct || rc=1
  start_server 1
  is_up 0 || rc=1
  goes chat.test 1 || rc=1
  goes video.test 1 || rc=1
  return $rc
}

all_lost() {
  local rc=0 i
  for i in 1 2 3; do stop_server $i; done
  for i in 0 1 2; do is_down $i || rc=1; done
  for i in video.test chat.test wiki.test bank.test; do fails $i || { echo "$i did not fail"; rc=1; }; done
  ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://$INTERNET_IP2/1k.bin && rc=1
  grep -q 'all: reconnecting' "$LOG" || rc=1
  direct || rc=1
  for i in 1 2 3; do start_server $i; done
  all_up 0 1 2 || rc=1
  each_at_its_server || rc=1
  return $rc
}

ends_clean() {
  local pid
  pid=$(cat "$STATE_DIR/roommate.pid")
  kill -TERM "$pid"
  wait_for 50 bash -c "! kill -0 $pid 2>/dev/null" || return 1
  echo "routes $ROUTES_BEFORE/$(route_count)"
  ns "$NS_C" ip route show
  ! ns "$NS_C" ip link show roommate0 2>/dev/null && [[ $(route_count) -eq $ROUTES_BEFORE ]] &&
    [[ $(ns "$NS_C" cat /etc/resolv.conf | sha256sum) == "$RESOLV_BEFORE" ]]
}

# Whatever happens below, no packet for a listed site may leave the device outside a connection to a server, and the
# network's resolver may not hear its name.
watch_leaks() {
  : >"$STATE_DIR/dns-domestic.log"
  ns "$NS_C" tcpdump -n -U -i eth0 -w "$STATE_DIR/leak.pcap" "net 203.0.113.0/24 or net 198.18.0.0/15" >/dev/null 2>&1 &
  DUMP=$!
  sleep 0.5
}
nothing_leaked() {
  local seen
  kill $DUMP
  wait $DUMP || true
  seen=$(tcpdump -n -r "$STATE_DIR/leak.pcap" 2>/dev/null | head -5)
  echo "packets: $seen; names: $(sort -u "$STATE_DIR/dns-domestic.log" | tr '\n' ' ')"
  [[ -z $seen ]] && ! grep -qE "$1" "$STATE_DIR/dns-domestic.log"
}
LISTED='^(video|chat|wiki|bank)\.test$'

if [[ ${EVERYTHING:-0} -eq 0 ]]; then
# The first time the client knows none of the lists; the leaks are watched for once it has them.
connect packet 1 2 3
check servers.all_connected all_up 0 1 2
sleep 1
watch_leaks
for data in packet stream; do
  if [[ $data == stream ]]; then
    connect stream 1 2 3
    check stream.all_connected all_up 0 1 2
  fi
  check $data.each_site_at_its_server each_at_its_server
  check $data.unlisted_goes_directly direct
  check $data.all_at_once all_at_once
  check $data.udp_and_ping udp_and_ping
  check $data.icmp_errors_arrive icmp_errors_arrive
  check $data.changed_order order_changes
  check $data.lost_server_taken_over taken_over
  check $data.all_lost_at_once all_lost
  check $data.routes_and_dns_restored ends_clean
done

# The list from the last time counts while its server cannot be reached.
known_from_last_time() {
  local rc=0
  stop_server 1
  connect packet 1 2 3
  all_up 1 2 || rc=1
  is_down 0 || rc=1
  fails video.test || rc=1
  goes chat.test 2 || rc=1
  ends_clean || rc=1
  start_server 1
  return $rc
}
check start.with_a_server_down known_from_last_time
# Nobody refuses the connection: the packets are lost, and the client has to give up by itself.
taken_over_from_a_silent_one() {
  local rc=0
  ns "$NS_I" tc qdisc add dev s1 root netem loss 100%
  connect packet 1 2 3
  all_up 1 2 || rc=1
  wait_for 125 goes chat.test 2 || rc=1
  fails video.test || rc=1
  ns "$NS_I" tc qdisc del dev s1 root
  is_up 0 || rc=1
  goes video.test 1 || rc=1
  ends_clean || rc=1
  return $rc
}
check start.with_a_silent_server taken_over_from_a_silent_one
check leaks.none nothing_leaked "$LISTED"

else
everything_last() { goes video.test 1 && goes wiki.test 4 && goes other.test 4 && goes $INTERNET_IP2 4; }
only_needed_ones() { ! grep -q 'server 2:' "$LOG"; }
everything_lost() {
  local rc=0
  stop_server 4
  is_down 1 || rc=1
  is_up 2 || rc=1
  goes video.test 1 || rc=1
  goes wiki.test 2 || rc=1
  fails other.test || { echo "other.test did not fail"; rc=1; }
  ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://$DOMESTIC_IP/1k.bin && { echo "went directly"; rc=1; }
  start_server 4
  is_up 1 || rc=1
  goes wiki.test 4 || rc=1
  return $rc
}
everything_takes_over() {
  local rc=0
  stop_server 1
  is_down 0 || rc=1
  goes video.test 4 || rc=1
  start_server 1
  is_up 0 || rc=1
  goes video.test 1 || rc=1
  return $rc
}
# The ones below are not needed, and end after a minute.
everything_first() {
  order 1 0 2
  goes video.test 4 && goes other.test 4 && wait_for 350 state_is 0 stopped && wait_for 5 state_is 2 stopped && goes video.test 4
}

give_ipv6
for data in packet stream; do
  connect $data 1 4 2
  check everything.$data.connected all_up 0 1
  sleep 1
  [[ $data == packet ]] && watch_leaks
  check everything.$data.gets_the_rest everything_last
  # The first time the client learns only from the server itself that it carries everything.
  [[ $data == packet ]] || check everything.the_ones_below_stay_out only_needed_ones
  check everything.$data.ipv6_blocked ipv6_blocked
  check everything.$data.lost everything_lost
  check everything.$data.takes_over everything_takes_over
  [[ $data == stream ]] || check everything.first_is_the_only_one everything_first
  check everything.$data.routes_and_dns_restored ends_clean
done
check everything.leaks_none nothing_leaked "$LISTED|^other\.test$"
check everything.ipv6_released ipv6_released
fi
