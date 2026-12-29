source "$HERE/lib.sh"

# `roommated setup` on a fresh server: it asks nothing, and what it makes serves a client. Then the changes an
# operator makes with `config set`, the way the app's Website screen does.
SETUP=$STATE_DIR/setup
CONF=$SETUP/server.toml
mkdir -p "$SETUP"
make_pki
make_cover

roommated_at() { ns "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$CONF" "$@"; }
key_line() { grep '^private_key' "$CONF"; }
start_server() {
  start_bg roommated "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$CONF"
  wait_for 50 listening "$NS_S" t 443
}
# Stops the client and waits for the process: a second one refuses to start while the first cleans up.
stop_client() {
  local pid
  pid=$(cat "$STATE_DIR/roommate.pid")
  kill "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  wait_for 50 bash -c "! ip netns exec $NS_C ip link show roommate0"
}
stop_server() {
  kill "$(cat "$STATE_DIR/roommated.pid")" 2>/dev/null || true
  wait_for 50 bash -c "! ip netns exec $NS_S ip link show roommated0"
}
restart_server() {
  stop_client
  stop_server
  start_server
}
client_from() {
  local name=$1
  mkdir -p "$STATE_DIR/roommate"
  { cat "$SETUP/$name.client"
    printf 'interface = "roommate0"\nstate_file = "%s/roommate/state"\nmax_reconnects = 2\nstats_interval_s = 2\n' "$STATE_DIR"
  } >"$STATE_DIR/$name.roommate.toml"
  chmod 600 "$STATE_DIR/$name.roommate.toml"
  start_bg roommate "$NS_C" "$ROOMMATE" up -c "$STATE_DIR/$name.roommate.toml" -v "${@:2}"
}
link_for() { roommated_at user config "$1" --server "$SERVER_IP" >"$SETUP/$2.client"; }
get_1m() { fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin; }

fresh() {
  roommated_at setup </dev/null || return 1
  [[ $(stat -c %a "$CONF") == 640 && -s $SETUP/catalog.toml && -e $SETUP/users.toml ]] &&
    grep -q '^pool = "10.66.0.0/24"' "$CONF" && "$ROOMMATED" -c "$CONF" --check
}
check setup.makes_what_is_missing fresh
again() {
  local before
  before=$(sha256sum "$SETUP"/*.toml)
  roommated_at setup </dev/null && [[ $(sha256sum "$SETUP"/*.toml) == "$before" ]]
}
check setup.changes_nothing_that_is_there again
"$ROOMMATED" -c "$CONF" config set server.certificate "$SETUP/certificate.pem" server.control "$SETUP/control.sock" \
  server.usage "$SETUP/usage.toml" routing.ranges "$SETUP/ranges.toml" routing.mode full tunnel.dns "$RESOLVER_IP"

# The server runs before it has users; the first one can connect at once.
start_server
ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
no_users_yet() {
  roommated_at status >"$SETUP/status" || return 1
  cat "$SETUP/status"
  grep -q ', running for' "$SETUP/status" && grep -q 'no enabled user yet' "$SETUP/status"
}
check setup.runs_and_asks_for_a_user no_users_yet
first_user() {
  roommated_at user add alice --server "$SERVER_IP" >"$SETUP/alice.client" 2>"$SETUP/alice.log" || { cat "$SETUP/alice.log"; return 1; }
  cat "$SETUP/alice.log"
  [[ $(stat -c %a "$SETUP/certificate.pem") == 600 ]] && grep -q '^pin = "' "$SETUP/alice.client" && ! grep -q '^sni' "$SETUP/alice.client"
}
check setup.first_user first_user
check setup.selftest_passes roommated_at selftest
import_link() {
  local link
  link=$(sed -n 's/^  roommate import //p' "$SETUP/alice.log")
  [[ $link == roommate://import/* ]] || return 1
  "$ROOMMATE" import "$link" -c "$STATE_DIR/alice.imported" && cmp -s "$STATE_DIR/alice.imported" "$SETUP/alice.client" &&
    [[ $(stat -c %a "$STATE_DIR/alice.imported") == 600 ]] &&
    ! "$ROOMMATE" import "$link" -c "$STATE_DIR/alice.imported" && "$ROOMMATE" import "$link" -c "$STATE_DIR/alice.imported" --force &&
    ! "$ROOMMATE" import "roommate://import/bm90IHRvbWwgWw" -c "$STATE_DIR/alice.bad"
}
check setup.import_link_gives_the_same_config import_link
sed 's/^pin = .*/pin = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"/' "$SETUP/alice.client" >"$SETUP/wrong.client"
client_from wrong
check setup.another_certificate_is_refused bash -c "sleep 3; ! ip netns exec $NS_C ip link show roommate0"
stop_client
client_from alice
check setup.connects_with_the_link_alone wait_for 100 tunnel_up
check setup.moves_to_quic wait_for 100 grep -q 'transport transport=2' "$STATE_DIR/roommate.log"
check setup.http_1m get_1m

# The operator's own certificate, sent on standard input as the app does. Sending it changes nothing yet.
# A server that does not trust the certificate's authority puts its fingerprint into links; one that does leaves
# the check to the client. SSL_CERT_FILE makes the test's authority a trusted one.
own_uploaded() {
  local out before
  before=$(sha256sum <"$CONF")
  if cat "$PKI/server.crt" "$PKI/ca.key" | roommated_at config import-certificate --json; then return 1; fi
  if roommated_at config set websocket.certificate files --json; then return 1; fi
  out=$(cat "$PKI/server.crt" "$PKI/server.key" | roommated_at config import-certificate --json) || { echo "$out"; return 1; }
  echo "$out"
  [[ $(sha256sum <"$CONF") == "$before" && $(stat -c %a "$SETUP/uploaded.pem") == 600 ]] && ! grep -q 'PRIVATE KEY' <<<"$out" || return 1
  out=$(roommated_at config set websocket.certificate files websocket.domain "$SNI" --json) || { echo "$out"; return 1; }
  echo "$out"
  grep -q '"new_links":true,"users":\["alice"\]' <<<"$out" && link_for alice trusted && ! grep -q '^pin' "$SETUP/trusted.client" || return 1
  ns "$NS_S" "$ROOMMATED" -c "$CONF" user config alice --server "$SERVER_IP" >"$SETUP/uploaded.client" &&
    grep -q '^pin = "' "$SETUP/uploaded.client" && ! cmp -s "$SETUP/uploaded.client" "$SETUP/alice.client"
}
check website.takes_an_uploaded_certificate own_uploaded
restart_server
client_from uploaded
check website.connects_with_the_uploaded_certificate wait_for 100 tunnel_up
stop_client
echo "ca_file = \"$PKI/ca.crt\"" >>"$SETUP/trusted.client"
client_from trusted
check website.connects_with_a_trusted_certificate wait_for 100 tunnel_up

# Another website: REALITY alone. A site that does not answer, or is for another name, is refused.
website() {
  local rc=0
  roommated_at config set "$@" --json >"$SETUP/website.out" || rc=$?
  cat "$SETUP/website.out"
  return $rc
}
other() { website reality.enabled true reality.target "$1" reality.server_names "$2" websocket.enabled false quic.enabled false; }
bad_site() {
  local before
  before=$(sha256sum <"$CONF")
  ! other "$SERVER_IP:9" "$COVER" && grep -q 'no HTTPS website answers' "$SETUP/website.out" &&
    ! other "$COVER_IP:443" wrong.test && grep -q 'no valid certificate for wrong.test' "$SETUP/website.out" &&
    [[ $(sha256sum <"$CONF") == "$before" ]]
}
check website.a_site_that_does_not_fit_is_refused bad_site
KEY=$(key_line)
# The address alone is enough: the name clients use follows it.
echo "$COVER_IP $COVER" >>"/etc/netns/$NS_S/hosts"
# The search looks at the few addresses around the website, as if the server were its neighbour.
finds_neighbour() {
  [[ $(roommated_at --reality-find 203.0.113.17/29) == "$COVER" ]] && ! roommated_at --reality-find 203.0.113.33/30
}
check website.search_finds_the_one_next_door finds_neighbour
another_site() {
  website reality.enabled true reality.target "$COVER" websocket.enabled false quic.enabled false && grep -q '"new_links":true,"users":\["alice"\]' "$SETUP/website.out" && [[ $(key_line) == "$KEY" ]]
}
check website.another_site another_site
restart_server
check website.another_site_selftest_passes roommated_at selftest
link_for alice reality
client_from reality
check website.connects_over_reality wait_for 100 tunnel_up
check website.reality_http_1m get_1m

# WebSocket besides REALITY, on its own port: old links keep working, and the client learns the new way.
both() {
  website websocket.enabled true websocket.certificate roommate websocket.address 0.0.0.0:8443 websocket.domain "" &&
    ! grep -q new_links "$SETUP/website.out"
}
check website.websocket_besides_reality both
restart_server
client_from reality
check website.old_link_still_connects wait_for 100 tunnel_up
WAYS=$STATE_DIR/reality.roommate.ways.toml
learned_both() {
  grep -q '^\[reality\]' "$WAYS" && grep -q '^\[websocket\]' "$WAYS" && ! grep -qE '^(token|secret)' "$WAYS" &&
    [[ $(stat -c %a "$WAYS") == 600 ]] && ! grep -q '^\[websocket\]' "$STATE_DIR/reality.roommate.toml"
}
check website.client_learns_the_new_way wait_for 50 learned_both
stop_client
client_from reality --via websocket
check website.old_link_connects_over_the_new_way wait_for 100 tunnel_up
over_websocket() { ns "$NS_C" ss -tnH state established dport = :8443 | grep -q .; }
check website.goes_over_websocket over_websocket

# The operator's own website, served by nginx. The operator edits nginx; Roommate only shows the lines.
stop_client
stop_server
WEB=$STATE_DIR/web
mkdir -p "$WEB/www"
echo site-ok >"$WEB/www/index.html"
write_nginx() {
  local listen=$1 lines=${2:-}
  cat >"$WEB/nginx.conf" <<EOF2
worker_processes 1;
pid $WEB/nginx.pid;
error_log $WEB/error.log warn;
events { worker_connections 256; }
http {
  access_log off;
  server {
    listen $listen ssl;
    http2 on;
    server_name $SNI;
    ssl_certificate $PKI/server.crt;
    ssl_certificate_key $PKI/server.key;
    ssl_protocols TLSv1.2 TLSv1.3;
    $lines
    location / { root $WEB/www; }
  }
}
EOF2
}
site_page() {
  [[ $(ns "$NS_C" curl -fsS --max-time 5 --cacert "$PKI/ca.crt" --resolve "$SNI:443:$SERVER_IP" "https://$SNI/") == site-ok ]]
}
write_nginx 443
start_bg web "$NS_S" nginx -c "$WEB/nginx.conf" -g 'daemon off;'
wait_for 50 listening "$NS_S" t 443
port_named() {
  roommated_at status >"$SETUP/status"
  cat "$SETUP/status"
  grep -q 'TCP port 443 is used by nginx, and REALITY needs it' "$SETUP/status"
}
check website.status_names_who_has_the_port port_named

# A fresh setup on a server that already has a website on 443: REALITY on another port, with that website.
BESIDE=$STATE_DIR/beside
beside_site() {
  local web_before
  web_before=$(sha256sum <"$WEB/nginx.conf")
  mkdir -p "$BESIDE"
  ns "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$BESIDE/server.toml" setup >"$BESIDE/said" </dev/null || return 1
  cat "$BESIDE/said"
  grep -q 'Chose port 8443 for devices, because port 443 is used by nginx' "$BESIDE/said" &&
    grep -q "your website $SNI in front" "$BESIDE/said" && grep -q 'open TCP port 8443\.' "$BESIDE/said" &&
    [[ $(sha256sum <"$WEB/nginx.conf") == "$web_before" ]]
}
check setup.website_on_443_becomes_the_cover beside_site
"$ROOMMATED" -c "$BESIDE/server.toml" config set server.certificate "$BESIDE/certificate.pem" server.control "$BESIDE/control.sock" \
  server.usage "$BESIDE/usage.toml" routing.ranges "$BESIDE/ranges.toml" routing.mode full tunnel.dns "$RESOLVER_IP"
ns "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$BESIDE/server.toml" user add alice --server "$SERVER_IP" >"$SETUP/beside.client" 2>/dev/null
start_bg roommated "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$BESIDE/server.toml"
wait_for 50 listening "$NS_S" t 8443
client_from beside
check setup.connects_beside_the_website wait_for 100 tunnel_up
check setup.beside_the_website_http_1m get_1m
check setup.website_still_on_443 site_page
check setup.visitors_on_the_other_port_see_it bash -c "[[ \$(ip netns exec $NS_C curl -fsS --max-time 5 --cacert $PKI/ca.crt --resolve $SNI:8443:$SERVER_IP https://$SNI:8443/) == site-ok ]]"
beside_status() {
  ns "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$BESIDE/server.toml" status | tee "$BESIDE/status"
  grep -q '^advice:   Devices connect on port 8443' "$BESIDE/status" && ns "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$BESIDE/server.toml" selftest
}
check setup.status_advises_port_443 beside_status
stop_client
stop_server

# nginx stays on 443 and passes the hidden path on.
in_front() {
  website reality.enabled false websocket.enabled true websocket.certificate web-server websocket.domain "$SNI" \
    websocket.listen "unix:$STATE_DIR/ws.sock" quic.enabled false || return 1
  roommated_at config list --json | jq -er .website.nginx >"$SETUP/lines" &&
    grep -q 'proxy_pass' "$SETUP/lines"
}
check website.own_site_in_front_gives_the_lines in_front
write_nginx 443 "$(cat "$SETUP/lines")"
ns "$NS_S" nginx -c "$WEB/nginx.conf" -s reload
start_bg roommated "$NS_S" env SSL_CERT_FILE="$PKI/ca.crt" "$ROOMMATED" -c "$CONF"
wait_for 50 test -S "$STATE_DIR/ws.sock"
check website.own_site_selftest_passes roommated_at selftest
check website.own_site_still_served site_page
link_for alice ws
echo "ca_file = \"$PKI/ca.crt\"" >>"$SETUP/ws.client"
client_from ws
check website.connects_through_nginx wait_for 100 tunnel_up
check website.through_nginx_http_1m get_1m

# nginx moves to a local port and REALITY takes 443, with the site behind it and the hidden path on it.
stop_client
stop_server
write_nginx 127.0.0.1:8443 "$(cat "$SETUP/lines")"
SITE_SHA=$(sha256sum <"$WEB/nginx.conf")
kill "$(cat "$STATE_DIR/web.pid")"
wait_for 50 bash -c "! ip netns exec $NS_S ss -ltnH sport = :443 | grep -q ."
start_bg web "$NS_S" nginx -c "$WEB/nginx.conf" -g 'daemon off;'
wait_for 50 listening "$NS_S" t 8443
behind() {
  website reality.enabled true reality.target 127.0.0.1:8443 reality.server_names "$SNI" &&
    roommated_at config list --json | grep -q '"website":{"kind":"own","name":"'"$SNI"'","reality":true,"websocket":true,"quic":false,"problem":"","port":8443,"listen":443,"advice":""'
}
check website.own_site_behind_reality behind
start_server
wait_for 50 test -S "$STATE_DIR/ws.sock"
check website.behind_reality_selftest_passes roommated_at selftest
check website.behind_reality_site_still_served site_page
check website.no_web_server_file_changed [ "$(sha256sum <"$WEB/nginx.conf")" = "$SITE_SHA" ]
link_for alice front
client_from front
check website.behind_reality_connects wait_for 100 tunnel_up
check website.behind_reality_http_1m get_1m
stop_client
client_from ws
check website.websocket_through_reality_port wait_for 100 tunnel_up

# QUIC for the site behind the web server: Roommate finds nginx's certificate only in the usual places, and says so.
no_certificate() {
  ! website quic.enabled true && grep -q "found no valid certificate for $SNI" "$SETUP/website.out"
}
check website.quic_without_a_certificate_is_refused no_certificate
quic_named() { website quic.enabled true websocket.cert "$PKI/server.crt" websocket.key "$PKI/server.key"; }
check website.quic_with_named_files quic_named
restart_server
wait_for 50 test -S "$STATE_DIR/ws.sock"
client_from ws
check website.moves_to_quic wait_for 300 grep -q 'transport transport=2' "$STATE_DIR/roommate.log"
check website.quic_http_1m get_1m
