source "$HERE/lib.sh"

SHORT_ID=a1b2c3d4e5f60718

KEYS=$("$ROOMMATED" --reality-keygen)
PRIV=$(sed -n 's/^private_key = "\(.*\)"$/\1/p' <<<"$KEYS")
PUB=$(sed -n 's/^public_key = "\(.*\)"$/\1/p' <<<"$KEYS")
WRONG_PUB=$("$ROOMMATED" --reality-keygen | sed -n 's/^public_key = "\(.*\)"$/\1/p')

SHAPING=${SHAPING:-reality}
EXTRA_TUNNEL_TOML="max_streams = 16
max_devices = 3
blocked_ports = [82]"
FRONT_NGINX=0
CLIENT_SNI=$COVER
EXTRA_SERVER_TOML="[reality]
listen = \"$SERVER_IP:443\"
target = \"$COVER_IP:443\"
server_names = [\"$COVER\"]
private_key = \"$PRIV\"
short_ids = [\"$SHORT_ID\"]
shaping = \"$SHAPING\""
CLIENT_REALITY="public_key = \"$PUB\"
short_id = \"$SHORT_ID\"
shaping = \"$SHAPING\""

make_pki
make_cover
start_stack
wait_for 50 listening "$NS_S" t 443

relayed() { grep -c "event=reality_relayed reason=$1" "$STATE_DIR/roommated.log"; }

cover_page() {
  local sni=$1
  [[ $(ns "$NS_C" curl -fsS --max-time 5 --cacert "$PKI/ca.crt" --resolve "$sni:443:$SERVER_IP" "https://$sni/") == cover-ok ]]
}
cover_cert() {
  local sni=$1
  ns "$NS_C" timeout 5 openssl s_client -connect $SERVER_IP:443 -servername "$sni" </dev/null 2>/dev/null |
    openssl x509 -noout -subject | grep -q "CN *= *$COVER"
}
plain_http() {
  ns "$NS_C" bash -c "printf 'GET / HTTP/1.0\r\n\r\n' | timeout 5 nc -q 3 $SERVER_IP 443" | grep -q '400'
}
h2_alpn() {
  ns "$NS_C" timeout 5 openssl s_client -connect $SERVER_IP:443 -servername $COVER -alpn h2 </dev/null 2>/dev/null |
    grep -q 'ALPN protocol: h2'
}
silent_then_close() {
  local t0 t1
  t0=$(date +%s)
  ns "$NS_C" bash -c "sleep 13 | timeout 20 nc $SERVER_IP 443" >/dev/null 2>&1 || true
  t1=$(date +%s)
  [[ $((t1 - t0)) -ge 9 ]] && [[ $(relayed 2) -ge 1 ]]
}

# The first 20 bytes of a TLS hello, then nothing: the cover site gets them, as after full silence.
half_hello_then_silence() {
  local before
  before=$(relayed 2)
  ns "$NS_C" bash -c "(printf '\\x16\\x03\\x01\\x02\\x00\\x01\\x00\\x01\\xfc\\x03\\x03ABCDEFGHI'; sleep 13) | timeout 20 nc $SERVER_IP 443" >/dev/null 2>&1 || true
  echo "before=$before after=$(relayed 2)"
  [[ $(relayed 2) -gt $before ]]
}

check mirror.cover_parameters_copied wait_for 50 grep -q 'event=reality_mirrored code=4588' "$STATE_DIR/roommated.log"
check probe.curl_gets_cover_page cover_page $COVER
check probe.cover_certificate cover_cert $COVER
check probe.other_sni_gets_cover_certificate cover_cert other.test
check probe.h2_negotiated_by_cover h2_alpn
check probe.plain_http_answered_by_cover plain_http
check probe.relays_logged bash -c "[[ \$(grep -c 'event=reality_relayed' '$STATE_DIR/roommated.log') -ge 5 ]]"
check probe.no_accepts_yet expect_fail grep -q 'event=reality_accepted' "$STATE_DIR/roommated.log"

ns "$NS_C" timeout 25 tcpdump -n -i eth0 -w "$STATE_DIR/hello.pcap" "tcp port 443" >/dev/null 2>&1 &
DUMP=$!
sleep 1
ns "$NS_C" curl -fsS --max-time 5 --cacert "$PKI/ca.crt" --resolve "$COVER:443:$SERVER_IP" "https://$COVER/" >/dev/null
sleep 1
start_client
check tunnel.up wait_for 100 tunnel_up
kill $DUMP 2>/dev/null || true
wait $DUMP 2>/dev/null || true
check tunnel.accepted_once bash -c "[[ \$(grep -c 'event=reality_accepted' '$STATE_DIR/roommated.log') -eq 1 ]]"
check tunnel.http_1m fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
check tunnel.http_32m fetch_and_hash "$NS_C" http://$INTERNET_IP 32m.bin
check tunnel.upload_8m upload_to 9000 upload
check tunnel.dns_resolves ns "$NS_C" bash -c "[[ \$($NET_HELPER resolve site.test) == $INTERNET_IP ]]"
check tunnel.icmp ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP
check tunnel.udp_echo ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 200 512

carried_by_tcp() {
  local cap=$STATE_DIR/carrier.pcap
  ns "$NS_C" timeout 5 tcpdump -n -i eth0 -w "$cap" "host $SERVER_IP" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
  wait $dump || true
  local udp tcp
  udp=$(tcpdump -n -r "$cap" udp 2>/dev/null | wc -l)
  tcp=$(tcpdump -n -r "$cap" "tcp port 443" 2>/dev/null | wc -l)
  echo "udp=$udp tcp=$tcp"
  [[ $udp -eq 0 && $tcp -gt 100 ]]
}
check tunnel.carried_by_tcp_443_only carried_by_tcp

inner_https() {
  local cap="$STATE_DIR/inner.pcap"
  ns "$NS_C" timeout 8 tcpdump -n -i eth0 -w "$cap" "tcp and host $SERVER_IP and port 443" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  for _ in 1 2 3; do
    ns "$NS_C" curl -fsS --max-time 5 --cacert "$PKI/ca.crt" --resolve "$COVER:443:$COVER_IP" "https://$COVER/" >/dev/null || return 1
  done
  wait $dump 2>/dev/null || true
  "$NET_HELPER" mid-records "$cap" 443 300 999
}
if [[ $SHAPING == reality ]]; then
  check shaping.inner_tls_handshake_sizes_hidden inner_https
else
  check shaping.control_inner_sizes_visible expect_fail inner_https
fi

check tunnel.no_leak_outside_tunnel no_leak tcp
check tunnel.no_vpn_sni_on_wire expect_fail bash -c "tcpdump -n -r '$STATE_DIR/hello.pcap' -A 2>/dev/null | grep -q '$SNI'"

same_flight() {
  local sizes cover ours
  sizes=$("$NET_HELPER" flight-sizes "$STATE_DIR/hello.pcap" 443)
  echo "$sizes"
  cover=$(head -1 <<<"$sizes" | cut -d' ' -f2)
  ours=$(tail -1 <<<"$sizes" | cut -d' ' -f2)
  local diff=$((cover > ours ? cover - ours : ours - cover))
  [[ $cover -gt 0 && $ours -gt 0 && $diff -le 100 ]]
}
check mirror.first_flight_size_matches_cover same_flight
check fingerprint.wire_ja4_matches_chrome "$NET_HELPER" same-ja4 "$STATE_DIR/hello.pcap" 443 "$HERE/../data/chrome-159-hello.bin"
check replay.hello_relayed_to_cover ns "$NS_C" "$NET_HELPER" replay-hello "$STATE_DIR/hello.pcap" $SERVER_IP 443
logged() { [[ $(relayed "$1") -ge 1 ]]; }
check replay.logged_as_replay logged 8

check probe.silent_connection_relayed_after_timeout silent_then_close
check probe.half_hello_relayed half_hello_then_silence

wrong_key() {
  local cfg=$STATE_DIR/roommate-wrong.toml
  write_client_config "$cfg" "$SECRET"
  sed -i "s|^public_key = .*|public_key = \"$WRONG_PUB\"|; s|^max_reconnects = .*|max_reconnects = 1|" "$cfg"
  local before
  before=$(relayed 5)
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/roommate-wrong.log" 2>&1
  local rc=$?
  echo "rc=$rc before=$before after=$(relayed 5)"
  cat "$STATE_DIR/roommate-wrong.log"
  [[ $rc -ne 0 && $(relayed 5) -gt $before ]]
}
check auth.wrong_server_key_gets_cover_and_fails wrong_key
wrong_secret() {
  local cfg=$STATE_DIR/roommate-badsecret.toml
  write_client_config "$cfg" "$(head -c32 /dev/urandom | base64 -w0)"
  local rc=0
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/roommate-badsecret.log" 2>&1 || rc=$?
  echo "rc=$rc"
  [[ $rc -eq 3 ]]
}
check auth.wrong_secret_exits_3 wrong_secret
# User commands take effect at once, through the control socket, without a reload.
cli_user() {
  local cfg=$STATE_DIR/roommate-cli.toml
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user add cli-user --server $SERVER_IP >"$cfg" 2>"$STATE_DIR/cli.err" || { cat "$STATE_DIR/cli.err"; return 1; }
  chmod 600 "$cfg"
  echo "max_reconnects = 1" >>"$cfg"
  cat "$STATE_DIR/cli.err"
  grep -q 'user cli-user added; applied' "$STATE_DIR/cli.err" || return 1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user list | grep -q '^cli-user	enabled$' || return 1
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/cli-added.log" 2>&1
  local added=$?
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user disable cli-user 2>"$STATE_DIR/cli-disable.err" || return 1
  cat "$STATE_DIR/cli-disable.err"
  grep -q 'user cli-user disabled; applied' "$STATE_DIR/cli-disable.err" || return 1
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/cli-disabled.log" 2>&1
  local disabled=$?
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user enable cli-user 2>/dev/null || return 1
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/cli-enabled.log" 2>&1
  local enabled=$?
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user remove cli-user 2>/dev/null || return 1
  ns "$NS_C" timeout 20 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/cli-removed.log" 2>&1
  local removed=$?
  echo "added=$added disabled=$disabled enabled=$enabled removed=$removed"
  [[ $added -eq 4 && $disabled -eq 3 && $enabled -eq 4 && $removed -eq 3 ]] && grep -q 'no catalog' "$STATE_DIR/cli-added.log" &&
    ! "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user list | grep -q cli-user
}
check roommated.user_commands_apply_at_once cli_user
# Ten `user add` at once: the edit lock keeps every one, and each says its change was applied.
parallel_adds() {
  local i pids=() bad=0
  for i in $(seq 1 10); do
    "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user add "par-$i" --server $SERVER_IP --json \
      >"$STATE_DIR/par-$i.json" 2>&1 &
    pids+=($!)
  done
  for i in "${pids[@]}"; do wait "$i" || bad=1; done
  for i in $(seq 1 10); do
    grep -q '"applied":{"state":"applied"' "$STATE_DIR/par-$i.json" || { cat "$STATE_DIR/par-$i.json"; bad=1; }
  done
  local listed
  listed=$("$ROOMMATED" -c "$STATE_DIR/roommated.toml" user list --json | grep -o '"name":"par-[0-9]*"' | wc -l)
  echo "listed=$listed"
  for i in $(seq 1 10); do "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user remove "par-$i" >/dev/null 2>&1; done
  [[ $bad -eq 0 && $listed -eq 10 ]]
}
check roommated.parallel_user_adds_all_kept parallel_adds
# M10c: a limited app key (forced command `roommated remote`) through a real sshd: it can manage
# users and read the status, and nothing else.
limited_key() {
  local d=$STATE_DIR/ssh out rc=0
  mkdir -p "$d" /run/sshd
  rm -f "$d"/host "$d"/app
  ssh-keygen -q -t ed25519 -N '' -f "$d/host" && ssh-keygen -q -t ed25519 -N '' -f "$d/app" -C 'roommate-app e2e' || return 1
  printf 'command="%s -c %s remote",restrict %s\n' "$ROOMMATED" "$STATE_DIR/roommated.toml" "$(cat "$d/app.pub")" >"$d/authorized_keys"
  cat >"$d/sshd_config" <<EOF2
ListenAddress $SERVER_IP:2200
HostKey $d/host
AuthorizedKeysFile $d/authorized_keys
PermitRootLogin prohibit-password
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
StrictModes no
PidFile $d/sshd.pid
EOF2
  start_bg sshd "$NS_S" /usr/sbin/sshd -D -e -f "$d/sshd_config"
  wait_for 50 listening "$NS_S" t 2200 || { cat "$STATE_DIR/sshd.log"; return 1; }
  rs() { ns "$NS_C" ssh -i "$d/app" -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
           -o LogLevel=ERROR -p 2200 root@$SERVER_IP "$@"; }
  out=$(rs roommated user add lim-1 --server $SERVER_IP --json) || { echo "$out"; return 1; }
  grep -q '"applied":{"state":"applied"' <<<"$out" || { echo "$out"; return 1; }
  [[ $(rs id -u) == 0 ]] || return 1
  rs roommated status --json | grep -q '"name":"lim-1"' || return 1
  out=$(rs roommated config set tunnel.mtu 1280 server.users /tmp/x 2>&1) && return 1
  out=$(rs sh -c id 2>&1) && return 1
  grep -q 'may only run roommated' <<<"$out" || { echo "$out"; return 1; }
  out=$(rs 2>&1 </dev/null) && return 1
  echo "no command: $out"
  out=$(rs roommated config set server.users /tmp/x 2>&1) && return 1
  echo "$out"
  out=$(rs roommated -c /tmp/x.toml status 2>&1) && return 1
  rs roommated user remove lim-1 --json >/dev/null || return 1
  kill "$(cat "$d/sshd.pid")"
  ! "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user list | grep -q lim-1
}
check roommated.limited_key_runs_only_roommated limited_key
# C11: the server manager (as the app runs it) through a real sshd, logging in with a P-256 device
# key that signs through the callback, as the Secure Enclave does. The key is limited, so access
# shows as limited and everything else goes through `roommated remote`.
MDRIVER=$BUILD/tests/e2e/manager_driver
manager_flow() {
  local d=$STATE_DIR/mgr out key
  [[ -x $MDRIVER ]] || { echo "no $MDRIVER"; return 1; }
  rm -rf "$d"
  mkdir -p "$d" /run/sshd
  ssh-keygen -q -t ed25519 -N '' -f "$d/host" || return 1
  out=$(echo '?{"do":"device_key.line"}' | "$MDRIVER" "$d/data" "E2E Mac") || { echo "$out"; return 1; }
  key=$(grep -oE 'ecdsa-sha2-nistp256 [A-Za-z0-9+/=]+ roommate-app E2E Mac [0-9-]+' <<<"$out") || { echo "$out"; return 1; }
  printf 'command="%s -c %s remote",restrict %s\n' "$ROOMMATED" "$STATE_DIR/roommated.toml" "$key" >"$d/authorized_keys"
  cat >"$d/sshd_config" <<EOF2
ListenAddress $SERVER_IP:2201
HostKey $d/host
AuthorizedKeysFile $d/authorized_keys
PermitRootLogin prohibit-password
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
StrictModes no
PidFile $d/sshd.pid
EOF2
  start_bg sshd-mgr "$NS_S" /usr/sbin/sshd -D -e -f "$d/sshd_config"
  wait_for 50 listening "$NS_S" t 2201 || { cat "$STATE_DIR/sshd-mgr.log"; return 1; }
  out=$(ns "$NS_C" "$MDRIVER" "$d/data" "E2E Mac" <<EOF2
{"do":"servers.add","name":"e2e","host":"$SERVER_IP","port":2201,"key":{"kind":"device"}}
{"do":"servers.trust","pending":"\$pending"}
{"do":"users.add","servers":["\$server"],"name":"mgr-1"}
{"do":"users.pause","server":"\$server","name":"mgr-1"}
{"do":"users.resume","server":"\$server","name":"mgr-1"}
{"do":"users.link","server":"\$server","name":"mgr-1"}
{"do":"access.list","server":"\$server"}
{"do":"settings.list","server":"\$server"}
{"do":"settings.set","server":"\$server","setting":"server.users","value":"/tmp/x"}
{"do":"servers.selftest","server":"\$server"}
{"do":"users.remove","server":"\$server","name":"mgr-1"}
{"do":"settings.set","server":"\$server","changes":{"reality.enabled":"false","websocket.enabled":"false"}}
EOF2
) || { echo "$out"; return 1; }
  echo "$out" >"$d/run1.log"
  local want
  for want in '"id":2,"result":{"id":"[^"]*","name":"e2e"[^}]*"state":"running"' \
              '"id":3,"result":{"results":\[{[^]]*"ok":true,"link":"roommate://' \
              '"id":4,"result":{"change":"disabled"' '"id":5,"result":{"change":"enabled"' \
              '"id":6,"result":{"name":"mgr-1","profile":' '"id":7,"result":{"limited":true' \
              '"id":8,"result":{"settings":\[{"key":' '"id":9,"error":{"kind":"limited_key","key":"","message":"[^"]*name files' \
              '"id":10,"result":{' '"id":11,"result":{"change":"removed"' '"id":12,"error":{.*no way in is enabled' \
              '"event":"servers".*"name":"mgr-1"'; do
    grep -qE "$want" <<<"$out" || { echo "missing: $want"; echo "$out"; return 1; }
  done
  # The server is kept; a new host key (a reinstalled server, or someone in between) is refused.
  kill "$(cat "$d/sshd.pid")"
  sleep 0.5
  rm -f "$d/host" "$d/host.pub"
  ssh-keygen -q -t ed25519 -N '' -f "$d/host" || return 1
  start_bg sshd-mgr "$NS_S" /usr/sbin/sshd -D -e -f "$d/sshd_config"
  wait_for 50 listening "$NS_S" t 2201 || return 1
  # The refresh is answered at once; the driver ends when the server's queue is done.
  out=$(printf '{"do":"servers.refresh"}\n' | ns "$NS_C" "$MDRIVER" "$d/data" "E2E Mac") || { echo "$out"; return 1; }
  kill "$(cat "$d/sshd.pid")"
  grep -q '"state":"unreachable","message":"[^"]*identity' <<<"$out" || { echo "$out"; return 1; }
  ! "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user list | grep -q mgr-1
}
check manager.drives_server_over_ssh manager_flow
check client.second_instance_refused expect_fail ns "$NS_C" timeout 10 "$ROOMMATE" up -c "$STATE_DIR/roommate.toml"
check tunnel.still_up_after_probes fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
check tcp.server_uses_bbr bash -c "ip netns exec $NS_S ss -tin state established '( sport = :443 )' | grep -qw bbr"
# TCP streams (CONNECT host:port over HTTP/2), opened by a probe that logs in like the client.
SPROBE=$BUILD/tests/e2e/stream_probe
sprobe() { ns "$NS_C" timeout 25 "$SPROBE" $SERVER_IP $COVER "$PUB" $SHORT_ID "$TOKEN" "$SECRET" "$@"; }
want_1m() { grep " 1m.bin\$" "$STATE_DIR/www/SHA256SUMS" | cut -d' ' -f1; }
stream_get() {
  local out
  out=$(sprobe get $INTERNET_IP:80 /1m.bin) || return 1
  echo "$out"
  grep -q '^streams true$' <<<"$out" && grep -q "^200 1048576 $(want_1m)\$" <<<"$out"
}
check streams.announced_and_get_1m stream_get
stream_many() {
  local out
  out=$(sprobe many 16 $INTERNET_IP:80 /1m.bin) || return 1
  echo "$out"
  [[ $(grep -c "^200 1048576 $(want_1m)\$" <<<"$out") -eq 16 ]]
}
check streams.16_parallel_gets stream_many
answer() {
  local target=$1 code=$2 out
  out=$(sprobe status "$target") || return 1
  echo "$out"
  grep -q "^$target $code\$" <<<"$out"
}
check streams.loopback_refused answer 127.0.0.1:22 403
check streams.private_10_refused answer 10.1.2.3:80 403
check streams.private_172_refused answer 172.16.0.1:80 403
check streams.private_192_refused answer 192.168.1.1:80 403
check streams.link_local_refused answer 169.254.169.254:80 403
check streams.pool_gateway_refused answer 10.66.0.1:53 403
check streams.own_address_refused answer $SERVER_IP:443 403
check streams.own_other_interface_refused answer $SERVER_NET_IP:22 403
check streams.blocked_port_refused answer $INTERNET_IP:82 403
check streams.name_refused answer site.test:80 400
check streams.closed_port_gives_502 answer $INTERNET_IP:81 502
held() {
  local out
  out=$(sprobe hold 20 $INTERNET_IP:80) || return 1
  echo "$out"
  grep -q '^ok 16 refused 4$' <<<"$out"
}
check streams.max_streams_enforced held
# max_devices = 3, one of them the client. Devices that went away do not count, connected ones are never
# pushed out, and other users are not affected.
device_limit() {
  local i a b cfg=$STATE_DIR/dl.toml rc=0
  for i in $(seq 6); do sprobe stay 0 | grep -q '^connected$' || { echo "login $i refused"; return 1; }; done
  sprobe stay 6 >"$STATE_DIR/stay-a" & a=$!
  sprobe stay 6 >"$STATE_DIR/stay-b" & b=$!
  wait_for 20 bash -c "grep -q connected '$STATE_DIR/stay-a' && grep -q connected '$STATE_DIR/stay-b'" || rc=1
  sprobe stay 0 >"$STATE_DIR/stay-c"
  echo "one more: exit=$? $(tr '\n' ' ' <"$STATE_DIR/stay-c")"
  grep -q '^error 6$' "$STATE_DIR/stay-c" || rc=1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user add dl --server $SERVER_IP >"$cfg" || rc=1
  TOKEN=$(sed -n 's/^token = "\(.*\)"$/\1/p' "$cfg") SECRET=$(sed -n 's/^secret = "\(.*\)"$/\1/p' "$cfg") \
    sprobe stay 0 | grep -q '^connected$' || { echo "another user refused"; rc=1; }
  # The refused user's own app says why, in words.
  write_client_config "$cfg" "$SECRET"
  sed -i 's/^max_reconnects = .*/max_reconnects = 0/; s/"roommate0"/"roommate9"/; s#^state_file = .*#state_file = "'"$STATE_DIR"'/dl.state"#' "$cfg"
  ns "$NS_C" timeout 5 "$ROOMMATE" services -c "$cfg" >"$STATE_DIR/dl.log" 2>&1
  grep 'as many devices as the server allows' "$STATE_DIR/dl.log" || { cat "$STATE_DIR/dl.log"; rc=1; }
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user remove dl
  wait $a || { echo "a was cut off"; rc=1; }
  wait $b || { echo "b was cut off"; rc=1; }
  grep -q 'event=device_limit name=e2e' "$STATE_DIR/roommated.log" || rc=1
  sprobe stay 0 | grep -q '^connected$' && fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin && return $rc
}
check users.device_limit device_limit
check streams.refusals_logged_by_code_only bash -c "grep 'event=stream_refused' '$STATE_DIR/roommated.log' | grep -q 'reason=' &&
  ! grep -qE '10\.1\.2\.3|172\.16\.0\.1|192\.168\.1\.1|169\.254\.169\.254|$INTERNET_IP:' '$STATE_DIR/roommated.log'"
check streams.counted_in_stats wait_for 50 grep -qE 'streams=[1-9][0-9]* streams_refused=[1-9]' "$STATE_DIR/roommated.log"
check tunnel.still_up_after_streams fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
# Packet mode baselines for the stream path below.
check baseline.packet_speed_under_2pct_loss speed_under_loss packet
check baseline.packet_upstream_during_download upstream_during_download packet
# The client's stream data path. TCP flows end in the client (lwIP); only their bytes cross,
# one CONNECT stream each. UDP, DNS and ICMP stay on the packet path.
ROOMMATE_PID=$(cat "$STATE_DIR/roommate.pid")
kill "$ROOMMATE_PID" 2>/dev/null || true
wait_for 100 expect_fail kill -0 "$ROOMMATE_PID"
EXTRA_CLIENT_TOML="${EXTRA_CLIENT_TOML:-}
data_path = \"stream\""
start_client
start_bg upload-sink-2 "$NS_N" "$NET_HELPER" upload-sink $INTERNET_IP 9001 "$STATE_DIR/upload2.sha"
check sdp.tunnel_up wait_for 100 tunnel_up
check sdp.http_1m_over_a_stream via_streams
check sdp.http_32m fetch_and_hash "$NS_C" http://$INTERNET_IP 32m.bin
check sdp.upload_8m upload_to 9001 upload2
check sdp.8_parallel_gets parallel_gets
if [[ $SHAPING == reality ]]; then
  check sdp.inner_tls_handshake_sizes_hidden inner_https
else
  check sdp.control_inner_sizes_visible expect_fail inner_https
fi
check sdp.closed_port_refused refused_fast $INTERNET_IP 81
check sdp.blocked_port_refused refused_fast $INTERNET_IP 82
check sdp.private_address_refused refused_fast 10.1.2.3 80
check sdp.dns_still_packets ns "$NS_C" bash -c "[[ \$($NET_HELPER resolve site.test) == $INTERNET_IP ]]"
check sdp.udp_still_packets ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 200 512
check sdp.icmp_still_packets ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP
check sdp.stream_speed_under_2pct_loss speed_under_loss stream
faster_than_packets() {
  local p s
  p=$(cat "$STATE_DIR/packet.speed") s=$(cat "$STATE_DIR/stream.speed")
  echo "packet=$p stream=$s"
  awk -v p="$p" -v s="$s" 'BEGIN { exit !(s > p) }'
}
check sdp.faster_than_packets_under_2pct_loss faster_than_packets
# Measurement: browser QUIC (HTTP/3) cannot become a stream (its reliability is inside its
# encryption), so it rides the packet path, here inside REALITY's TCP. How does it fare under the
# same loss, next to TCP on each path?
start_h3_site
check sdp.h3_speed_under_2pct_loss load_under_loss h3 h3
loss_report() {
  local k
  for k in packet stream h3; do
    echo "$k bytes_per_s=$(cat "$STATE_DIR/$k.speed") rtt_p50_p90_ms=$(cat "$STATE_DIR/$k.rtt")"
  done
}
check report.reality_2pct_loss loss_report
check sdp.stream_upstream_during_download upstream_during_download stream
# No inner ACK rhythm: the app's ACKs end in the client; upstream carries only window updates.
fewer_upstream() {
  local p s
  p=$(cat "$STATE_DIR/packet.up") s=$(cat "$STATE_DIR/stream.up")
  echo "packet=$p stream=$s"
  [[ $((s * 4)) -lt $p ]]
}
check sdp.no_inner_ack_rhythm fewer_upstream
check sdp.still_up_after_all fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
check privacy.no_names_in_server_log expect_fail grep -qiE "$COVER|site.test" "$STATE_DIR/roommated.log"
# The suite's user has moved well over 1 MB both ways by now (downloads, uploads, streams).
e2e_status() {
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" status --json >"$STATE_DIR/status.json" || return 1
  cat "$STATE_DIR/status.json"
  jq -e '.users[] | select(.name == "e2e") | .total.down' "$STATE_DIR/status.json" >"$STATE_DIR/e2e-down" || return 1
  jq -e '.running and .configured and .reality.port == 443 and (.users[] | select(.name == "e2e") |
    .connected >= 1 and .month.down > 1000000 and .month.up > 1000000 and .total.down >= .month.down)' "$STATE_DIR/status.json"
}
check roommated.status_shows_user_traffic e2e_status
check roommated.status_text_for_people bash -c "\"$ROOMMATED\" -c \"$STATE_DIR/roommated.toml\" status | grep -E '^  e2e +enabled +connected +this month: .* MB up, .* MB down'"
# Last, because it ends the suite's own tunnel: disabling a connected user closes their session at
# once, and their client cannot log in again.
revoke_connected() {
  local pid out before after rate downloads
  pid=$(cat "$STATE_DIR/roommate.pid")
  # A download and a UDP flow are running, and both must stop on the server at once.
  ns "$NS_C" curl -s -o /dev/null --max-time 60 --limit-rate 2M http://$INTERNET_IP/32m.bin &
  ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 1000000 512 >/dev/null 2>&1 &
  sleep 2
  net_bytes() { ns "$NS_S" cat /sys/class/net/n0/statistics/rx_bytes /sys/class/net/n0/statistics/tx_bytes | awk "{ s += \$1 } END { print s }"; }
  downloads() { ns "$NS_S" ss -Htn state established dst $INTERNET_IP dport = :80 | wc -l; }
  before=$(net_bytes); sleep 1; rate=$(($(net_bytes) - before)); downloads=$(downloads)
  out=$("$ROOMMATED" -c "$STATE_DIR/roommated.toml" user disable e2e 2>&1) || { echo "$out"; return 1; }
  echo "$out"
  grep -qE 'user e2e disabled; applied, [1-9][0-9]* sessions? closed' <<<"$out" || return 1
  sleep 0.5
  before=$(net_bytes); sleep 1; after=$(($(net_bytes) - before))
  echo "bytes in a second: $rate before, $after after; downloads: $downloads before, $(downloads) after"
  [[ $rate -gt 1000000 && $downloads -ge 1 && $after -lt 20000 && $(downloads) -eq 0 ]] || return 1
  wait_for 150 bash -c "! kill -0 $pid" || { echo "client still running"; return 1; }
  grep -q 'event=session_revoked name=e2e' "$STATE_DIR/roommated.log" && grep -qi 'rejected' "$STATE_DIR/roommate.log"
}
check roommated.disable_closes_connected_session revoke_connected
# Counts survive a restart: SIGTERM writes them, the next start reads them back, and a stopped
# server's status reads the file.
usage_kept() {
  local pid before after
  before=$(cat "$STATE_DIR/e2e-down")
  pid=$(cat "$STATE_DIR/roommated.pid")
  kill -TERM "$pid"
  wait_for 100 bash -c "! kill -0 $pid" || { echo "server did not stop"; return 1; }
  grep -A3 '^\[total_bytes\]' "$STATE_DIR/usage.toml"
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" status --json | grep -q '"running":false' || return 1
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  wait_for 50 test -S "$STATE_DIR/control.sock" || return 1
  after=$("$ROOMMATED" -c "$STATE_DIR/roommated.toml" status --json |
    jq -e 'select(.running) | .users[] | select(.name == "e2e") | .total.down') || return 1
  echo "before=$before after=$after"
  [[ $after -ge $before ]]
}
check roommated.usage_kept_across_restart usage_kept
