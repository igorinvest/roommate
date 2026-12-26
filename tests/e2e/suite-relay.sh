source "$HERE/lib.sh"

# The relay: curl as the browser, with an HTTPS proxy over HTTP/2. For this server the test's own authority is a
# public one (SSL_CERT_FILE).
export SSL_CERT_FILE=$PKI/ca.crt
DIRECT_TLS=1
EXTRA_SERVER_TOML="[relay]
enabled = true"
DNS_ANSWERS="site.test=$INTERNET_IP other.test=$INTERNET_IP2 private.test=10.0.0.5 loop.test=127.0.0.1 own.test=$SERVER_IP"
printf '127.0.0.1 localhost\n%s %s\n' "$SERVER_IP" "$SNI" >"/etc/netns/$NS_C/hosts"

CONF=$STATE_DIR/roommated.toml
roommated_cli() { ns "$NS_S" "$ROOMMATED" -c "$CONF" "$@"; }
start_server() { start_bg roommated "$NS_S" "$@" "$ROOMMATED" -c "$CONF"; }
stop_server() {
  kill "$(cat "$STATE_DIR/roommated.pid")" 2>/dev/null || true
  wait_for 50 bash -c "! ip netns exec $NS_S ip link show roommated0"
}

start_stack

relay_data() {
  roommated_cli user relay e2e >"$STATE_DIR/relay.txt" || return 1
  PROXY=$(sed -n 's/^proxy = //p' "$STATE_DIR/relay.txt")
  LOGIN="$(sed -n 's/^user = //p' "$STATE_DIR/relay.txt"):$(sed -n 's/^password = //p' "$STATE_DIR/relay.txt")"
  SIGN_IN_HOST=$(sed -n 's/^sign_in_host = //p' "$STATE_DIR/relay.txt")
  [[ $PROXY == "https://$SNI:443" && ${#LOGIN} -gt 60 && $SIGN_IN_HOST == *."$SNI" ]] && ! grep -qF "$SECRET" "$STATE_DIR/relay.txt"
}
check relay.command_prints_what_a_browser_needs relay_data

# A browser: curl's arguments after the options for the proxy. -p: CONNECT for http:// too.
browser() { ns "$NS_C" curl -sS --max-time 20 --proxy-http2 --proxy-cacert "$PKI/ca.crt" -x "${PROXY}" -p "$@"; }
signed_in() { browser -U "$LOGIN" "$@"; }
# download COMMAND URL FILE: the file arrives whole.
whole() {
  local want got
  want=$(grep " $3\$" "$STATE_DIR/www/SHA256SUMS" | cut -d' ' -f1)
  got=$("$1" -f "$2/$3" | sha256sum | cut -d' ' -f1)
  [[ $want == "$got" ]]
}
# What the proxy answers to CONNECT. curl tells it only in its trace.
answers() {
  local out
  out=$("$@" -v --trace-config h2-proxy -o /dev/null 2>&1) || true
  sed -n 's/.*got http status: \([0-9]*\).*/\1/p' <<<"$out" | tr '\n' ' ' | sed 's/ $//'
}
answers_are() {
  local want=$1 got
  shift
  got=$(answers "$@")
  echo "answers: $got, expected: $want"
  [[ $got == "$want" ]]
}

check relay.site_opens_by_name whole signed_in http://site.test 1m.bin
over_http2() { signed_in -v -o /dev/null http://site.test/1k.bin 2>&1 | grep -q 'CONNECT tunnel: HTTP/2 negotiated'; }
check relay.speaks_http2 over_http2
check relay.exit_is_server grep -q "^$SERVER_NET_IP " "$STATE_DIR/http-internet.log"
check relay.site_opens_by_address whole signed_in http://$INTERNET_IP 1k.bin
check relay.large_download whole signed_in http://site.test 32m.bin
upload() {
  rm -f "$STATE_DIR/upload.sha"
  head -c 8388608 /dev/urandom >"$STATE_DIR/up.bin"
  # The sink says nothing back, so curl waits for an answer until its time is up. Without these headers the request
  # is known to the byte.
  signed_in --max-time 5 -H Host: -H User-Agent: -H Accept: -H Expect: -H Content-Type: \
    --data-binary "@$STATE_DIR/up.bin" http://site.test:9000/u || true
  wait_for 25 test -s "$STATE_DIR/upload.sha" || return 1
  [[ $({ printf 'POST /u HTTP/1.1\r\nContent-Length: 8388608\r\n\r\n'; cat "$STATE_DIR/up.bin"; } | sha256sum | cut -d' ' -f1) == $(cat "$STATE_DIR/upload.sha") ]]
}
check relay.upload upload
# A browser's first message can come in many small pieces.
small_pieces() {
  ns "$NS_C" ip route add $SERVER_IP/32 via $ISP_CLIENT_IP advmss 200
  local rc=0
  whole signed_in http://site.test 1k.bin || rc=1
  ns "$NS_C" ip route del $SERVER_IP/32
  return $rc
}
check relay.first_message_in_pieces small_pieces

WRONG="${LOGIN%?}$([[ ${LOGIN: -1} == A ]] && echo B || echo A)"
no_requests() { [[ $(wc -l <"$STATE_DIR/http-internet.log") -eq $1 ]]; }
open_to_nobody() {
  local before rc=0
  before=$(wc -l <"$STATE_DIR/http-internet.log")
  answers_are 400 browser http://site.test/1k.bin || rc=1
  answers_are 400 browser -U "$WRONG" http://site.test/1k.bin || rc=1
  answers_are 400 browser -U "nobody:nothing" http://site.test/1k.bin || rc=1
  answers_are 400 browser -U "$TOKEN:$SECRET" http://site.test/1k.bin || rc=1
  answers_are 400 browser --proxy-header "Proxy-Authorization: Bearer ${LOGIN#*:}" http://site.test/1k.bin || rc=1
  no_requests "$before" || rc=1
  return $rc
}
check relay.no_key_or_a_wrong_one_is_refused open_to_nobody
key_with_the_request() { answers_are 200 signed_in http://site.test/1k.bin; }
check relay.key_taken_with_the_request key_with_the_request
# Chrome sends the key only after a 407, which only the secret host gives. There is no such site, so with the right
# key the answer is an error, and with a wrong one it is not another question.
secret_host_asks() {
  answers_are 407 browser http://$SIGN_IN_HOST/ && answers_are 502 signed_in http://$SIGN_IN_HOST/ &&
    answers_are 400 browser -U "$WRONG" http://$SIGN_IN_HOST/ && answers_are 400 browser http://x$SIGN_IN_HOST/
}
check relay.only_the_secret_host_asks_for_the_key secret_host_asks

private_refused() {
  local host rc=0
  for host in private.test loop.test own.test 127.0.0.1 $SERVER_IP 10.66.0.1 192.168.1.1 169.254.169.254; do
    echo "$host"
    answers_are 403 signed_in "http://$host:2222/" || rc=1
  done
  answers_are 403 signed_in http://site.test:25/ || rc=1
  answers_are 502 signed_in http://no-such-site.test/ || rc=1
  return $rc
}
check relay.private_addresses_refused_behind_names_too private_refused

# What a stranger sees must not depend on who answers: the relay has HTTP/2, the WebSocket front HTTP/1.1.
stranger_get() {
  local v
  for v in http2 http1.1; do
    ns "$NS_C" curl -sS --max-time 5 --$v --cacert "$PKI/ca.crt" -D "$STATE_DIR/$v.head" -o "$STATE_DIR/$v.body" -w '%{http_version} %{http_code}\n' https://$SNI/ >"$STATE_DIR/$v.code"
    cat "$STATE_DIR/$v.code" "$STATE_DIR/$v.head"
    tail -n +2 "$STATE_DIR/$v.head" | cut -d: -f1 | tr '[:upper:]' '[:lower:]' | sort -u >"$STATE_DIR/$v.names"
  done
  [[ $(cat "$STATE_DIR/http2.code") == "2 404" && $(cat "$STATE_DIR/http1.1.code") == "1.1 404" ]] &&
    cmp "$STATE_DIR/http2.body" "$STATE_DIR/http1.1.body" && grep -q '404 Not Found' "$STATE_DIR/http2.body" &&
    diff "$STATE_DIR/http2.names" "$STATE_DIR/http1.1.names"
}
check relay.stranger_gets_the_same_page stranger_get
stranger_head() { [[ $(ns "$NS_C" curl -sSI --max-time 5 --http2 --cacert "$PKI/ca.crt" -o /dev/null -w '%{http_code}' https://$SNI/) == 404 ]]; }
check relay.stranger_head stranger_head
# The list of sites, for the browser extension. Without the key there is nothing at this address.
sites() { ns "$NS_C" curl -sS --max-time 5 --cacert "$PKI/ca.crt" -w '%{http_code}' "$@" https://$SNI/sites; }
sites_with_the_key_only() {
  local v rc=0
  [[ $(sites -u "$LOGIN") == '{"all":true,"services":[]}200' ]] || rc=1
  for v in http2 http1.1; do
    [[ $(sites --$v) == "$(cat "$STATE_DIR/http2.body")"*404 ]] || rc=1
    [[ $(sites --$v -u "$WRONG") == *"404 Not Found"*404 ]] || rc=1
  done
  [[ $(sites -u "$LOGIN" -X POST) == *404 ]] || rc=1
  return $rc
}
check relay.list_of_sites_needs_the_key sites_with_the_key_only
stranger_connect_http1() {
  local out
  out=$(ns "$NS_C" curl -sS -v --max-time 5 --proxy-cacert "$PKI/ca.crt" -x "$PROXY" -p -U "$LOGIN" http://site.test/ 2>&1) || true
  grep '^<' <<<"$out"
  grep -q '^< HTTP/1.1 400' <<<"$out"
}
check relay.connect_over_http1_is_an_error stranger_connect_http1
# No protocol offered at all, and something that is not TLS.
other_strangers() {
  printf 'GET / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n' "$SNI" |
    ns "$NS_C" timeout 5 openssl s_client -quiet -servername $SNI -connect $SERVER_IP:443 2>/dev/null | head -1 | grep '404 Not Found' || return 1
  ns "$NS_C" bash -c "printf 'GET / HTTP/1.1\r\n\r\n' | timeout 5 nc $SERVER_IP 443 | head -c 100" || true
  whole signed_in http://site.test 1k.bin
}
check relay.other_strangers_do_no_harm other_strangers

# WebSocket clients come to the same port, with the same certificate, at the same time.
start_client
check relay.websocket_client_connects wait_for 100 tunnel_up
both_at_once() {
  local rc=0
  whole signed_in http://site.test 32m.bin &
  local pid=$!
  fetch_and_hash "$NS_C" http://$INTERNET_IP 8m.bin || rc=1
  wait $pid || rc=1
  return $rc
}
check relay.works_beside_websocket both_at_once
kill "$(cat "$STATE_DIR/roommate.pid")" || tail -5 "$STATE_DIR/roommate.log"
wait_for 50 expect_fail tunnel_up

down_bytes() { roommated_cli status --json | jq '.users[] | select(.name == "e2e") | .total.down'; }
counted() {
  local before after
  before=$(down_bytes)
  whole signed_in http://site.test 8m.bin || return 1
  after=$(down_bytes)
  echo "before=$before after=$after"
  [[ $((after - before)) -ge 8388608 && $((after - before)) -lt 9000000 ]]
}
check relay.traffic_counted_per_user counted

paused_user() {
  local rc=0 start
  signed_in --limit-rate 1M -o /dev/null http://site.test/32m.bin 2>"$STATE_DIR/paused.err" &
  local pid=$!
  sleep 2
  roommated_cli user disable e2e 2>&1 | tee "$STATE_DIR/disable.out"
  grep -qE 'applied, [1-9]' "$STATE_DIR/disable.out" || rc=1
  start=$(date +%s)
  wait $pid && { echo "the download went on"; rc=1; }
  [[ $(($(date +%s) - start)) -lt 5 ]] || { echo "ended late"; rc=1; }
  answers_are 400 signed_in http://site.test/1k.bin || rc=1
  roommated_cli user enable e2e || rc=1
  whole signed_in http://site.test 1k.bin || rc=1
  return $rc
}
check relay.paused_user_is_cut_off paused_user

# Listed mode after a restart, with the key from before.
cat >"$STATE_DIR/catalog.toml" <<EOF
version = "1"

[[service]]
id = "svc-site"
name = "Site"
domains = ["site.test"]
prefixes = []

[[service]]
id = "svc-off"
name = "Off"
default = false
domains = ["other.test"]
prefixes = []
EOF
stop_server
roommated_cli config set routing.mode listed routing.catalog "$STATE_DIR/catalog.toml" routing.ranges "$STATE_DIR/ranges.toml"
start_server
wait_for 50 listening "$NS_S" t 443
check relay.key_works_after_restart key_with_the_request
listed_only() {
  whole signed_in http://site.test 1k.bin && answers_are 403 signed_in http://other.test/1k.bin &&
    answers_are 403 signed_in http://$INTERNET_IP/1k.bin
}
check relay.listed_mode_refuses_other_names listed_only
stop_server

# A certificate that browsers do not trust: only the relay stays off.
start_server env -u SSL_CERT_FILE
wait_for 50 listening "$NS_S" t 443
untrusted() {
  cat "$STATE_DIR/roommated.log"
  grep -q 'no public authority vouches for it' "$STATE_DIR/roommated.log" && grep -q 'the relay is off' "$STATE_DIR/roommated.log" &&
    [[ $(answers signed_in http://site.test/) != *200* ]] &&
    [[ $(ns "$NS_C" curl -s --cacert "$PKI/ca.crt" -o /dev/null -w '%{http_code}' https://$SNI/) == 404 ]]
}
check relay.off_without_a_trusted_certificate untrusted
stop_server

# Turning it on with `config set`: refused while it could not work, and given a port that REALITY does not have.
make_cover
KEYS=$("$ROOMMATED" --reality-keygen | sed -n 's/^private_key = //p')
cat >"$CONF" <<EOF
[tunnel]
pool = "10.66.0.0/24"
dns = ["$RESOLVER_IP"]
[reality]
listen = "0.0.0.0:443"
target = "$COVER_IP:443"
server_names = ["$COVER"]
private_key = $KEYS
short_ids = ["01"]
[websocket]
enabled = false
certificate = "roommate"
[routing]
mode = "full"
[server]
users = "$STATE_DIR/users.toml"
control = "$STATE_DIR/control.sock"
usage = "$STATE_DIR/usage.toml"
certificate = "$STATE_DIR/certificate.pem"
[log]
format = "kv"
EOF
turn_on() {
  local before
  before=$(sha256sum <"$CONF")
  roommated_cli config set relay.enabled true && return 1
  [[ $(sha256sum <"$CONF") == "$before" ]] || return 1
  roommated_cli config set relay.enabled true websocket.domain $SNI && return 1
  roommated_cli config set relay.enabled true websocket.domain $SNI websocket.certificate files \
    websocket.cert "$PKI/server.crt" websocket.key "$PKI/server.key" || return 1
  roommated_cli config get websocket.address | grep -qx '"0.0.0.0:8443"'
}
check relay.turned_on_only_when_it_can_work turn_on
start_server
wait_for 50 listening "$NS_S" t 8443
alone() {
  PROXY=https://$SNI:8443
  whole signed_in http://site.test 1k.bin || return 1
  [[ $(ns "$NS_C" curl -s --http1.1 --cacert "$PKI/ca.crt" -o "$STATE_DIR/alone.body" -w '%{http_code}' https://$SNI:8443/) == 404 ]] &&
    cmp "$STATE_DIR/alone.body" "$STATE_DIR/http1.1.body"
}
check relay.works_without_websocket alone
stop_server

# Another program has the port.
start_bg squatter "$NS_S" "$NET_HELPER" http-files 0.0.0.0 8443 "$STATE_DIR/www"
wait_for 50 listening "$NS_S" t 8443
start_server
port_taken() {
  wait_for 50 listening "$NS_S" t 443 || return 1
  cat "$STATE_DIR/roommated.log"
  grep -q 'event=setup_failed.* port=8443' "$STATE_DIR/roommated.log" &&
    ns "$NS_C" curl -fsS --max-time 5 --cacert "$PKI/ca.crt" --resolve $COVER:443:$SERVER_IP https://$COVER/ | grep -qx cover-ok
}
check relay.taken_port_leaves_reality_working port_taken
