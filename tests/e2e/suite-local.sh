source "$HERE/lib.sh"

ROUTES_BEFORE=$(route_count)
RESOLV_BEFORE=$(ns "$NS_C" cat /etc/resolv.conf | sha256sum)

EXTRA_TUNNEL_TOML="${EXTRA_TUNNEL_TOML:-}
blocked_ports = [82]"
start_stack
give_ipv6
check ipv6.direct_without_the_tunnel ipv6_direct
ns "$NS_C" timeout 25 tcpdump -U --immediate-mode -n -i eth0 -w "$STATE_DIR/hello.pcap" "tcp port 443" >/dev/null 2>&1 &
DUMP=$!
sleep 1
start_client

check tunnel.up wait_for 100 tunnel_up
kill $DUMP 2>/dev/null || true
wait $DUMP 2>/dev/null || true
check fingerprint.wire_ja4_matches_chrome "$NET_HELPER" same-ja4 "$STATE_DIR/hello.pcap" 443 "$HERE/../data/chrome-159-websocket-hello.bin"
check ipv6.cannot_go_around_the_tunnel wait_for 50 ipv6_blocked
check ipv6.local_network_still_reached bash -c "ip netns exec $NS_C ip -6 route get 2001:db8:1::7 | grep -q 'dev eth0'"
if [[ $TRANSPORT == quic ]]; then
  check tunnel.switched_to_quic wait_for 50 grep -q 'transport transport=2' "$STATE_DIR/roommate.log"
  kill -HUP "$(cat "$STATE_DIR/roommated.pid")"
  check quic.hup_reloads_certificate wait_for 50 grep -q 'event=certificate_reloaded' "$STATE_DIR/roommated.log"
fi
check tunnel.http_1m fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
check tunnel.http_32m fetch_and_hash "$NS_C" http://$INTERNET_IP 32m.bin

parallel_fetch() {
  local pids=() ok=0
  for i in $(seq 8); do
    fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin &
    pids+=($!)
  done
  for p in "${pids[@]}"; do wait "$p" || ok=1; done
  return $ok
}
check tunnel.http_parallel_8 parallel_fetch

exit_ip_is_server() { grep -q "^$SERVER_NET_IP " "$STATE_DIR/http-internet.log"; }
check tunnel.exit_ip_is_server exit_ip_is_server

check tunnel.upload_8m upload_to 9000 upload

check tunnel.dns_from_server_resolver ns "$NS_C" bash -c "grep -q 'nameserver $RESOLVER_IP' /etc/resolv.conf"
check tunnel.dns_resolves ns "$NS_C" bash -c "[[ \$($NET_HELPER resolve site.test) == $INTERNET_IP ]]"
# A blocked port is closed for packets too; the server itself still reaches it.
start_bg http-blocked "$NS_N" "$NET_HELPER" http-files $INTERNET_IP 82 "$WWW"
check blocked.port_is_up wait_for 50 ns "$NS_S" curl -fsS --max-time 3 -o /dev/null http://$INTERNET_IP:82/1m.bin
check blocked.closed_for_packets expect_fail ns "$NS_C" curl -fsS --max-time 4 -o /dev/null http://$INTERNET_IP:82/1m.bin
check tunnel.icmp ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP
check tunnel.udp_echo ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 200 512
check tunnel.mtu_1280_df ns "$NS_C" ping -c1 -W2 -M do -s 1252 $INTERNET_IP
check tunnel.mtu_over_1280_refused expect_fail ns "$NS_C" ping -c1 -W2 -M do -s 1300 $INTERNET_IP
# net-setup: clients never reach the server host itself through the tunnel.
check firewall.host_service_up_locally ns "$NS_S" curl -fsS --max-time 3 -o /dev/null http://127.0.0.1:2222/
check firewall.gateway_address_blocked expect_fail ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://10.66.0.1:2222/
check firewall.server_other_address_blocked expect_fail ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://$SERVER_NET_IP:2222/
check firewall.gateway_ping_blocked expect_fail ns "$NS_C" ping -c1 -W2 10.66.0.1

check tunnel.no_leak_outside_tunnel no_leak "(tcp or udp)"

carried_by() {
  local cap=$STATE_DIR/carrier.pcap
  ns "$NS_C" timeout 5 tcpdump -n -i eth0 -w "$cap" "host $SERVER_IP and port 443" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
  wait $dump || true
  local udp tcp
  udp=$(tcpdump -n -r "$cap" udp 2>/dev/null | wc -l)
  tcp=$(tcpdump -n -r "$cap" tcp 2>/dev/null | wc -l)
  echo "udp=$udp tcp=$tcp"
  if [[ $1 == quic ]]; then
    [[ $udp -gt 700 && $tcp -lt 20 ]]
  else
    [[ $udp -eq 0 && $tcp -gt 100 ]]
  fi
}
check tunnel.carried_by_$TRANSPORT carried_by "$TRANSPORT"

throughput_under_loss() {
  ns "$NS_C" tc qdisc add dev eth0 root netem delay 25ms loss 2%
  ns "$NS_I" tc qdisc add dev c0 root netem delay 25ms loss 2%
  local speed rc=0
  ns "$NS_C" ping -c5 -i0.2 -q $INTERNET_IP | tail -1 | sed 's/^/idle /'
  ns "$NS_C" bash -c "sleep 2; ping -c10 -i0.2 -q $INTERNET_IP | tail -1 | sed 's/^/load /'" &
  local pinger=$!
  speed=$(ns "$NS_C" curl -s -o /dev/null --max-time 180 -w '%{speed_download}' http://$INTERNET_IP/8m.bin) || rc=$?
  wait "$pinger"
  ns "$NS_C" tc qdisc del dev eth0 root
  ns "$NS_I" tc qdisc del dev c0 root
  echo "bytes_per_s=$speed"
  echo "$speed" >"${ROOMMATE_E2E_METRICS:-/tmp/e2e-metrics}-loss2-$TRANSPORT"
  [[ $rc -eq 0 ]]
}
check tunnel.throughput_2pct_loss throughput_under_loss

PROBE=$BUILD/tests/e2e/quic_probe
check quic.initial_without_token_ignored ns "$NS_C" "$PROBE" $SERVER_IP 443 none
check quic.initial_with_forged_token_ignored ns "$NS_C" "$PROBE" $SERVER_IP 443 forged
# One user's QUIC token opens neither another user's session nor their own with another user's secret.
swapped_tokens_refused() {
  local cfg=$STATE_DIR/swap.toml rc=0 before
  before=$(grep -c "event=quic_rejected reason=2" "$STATE_DIR/roommated.log")
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user add swap --server $SERVER_IP >"$cfg" || return 1
  ns "$NS_C" timeout 25 "$BUILD/tests/e2e/quic_swap_probe" $SERVER_IP "$SNI" "$PKI/ca.crt" "$TOKEN" "$SECRET" \
    "$(sed -n 's/^token = "\(.*\)"$/\1/p' "$cfg")" "$(sed -n 's/^secret = "\(.*\)"$/\1/p' "$cfg")" || rc=1
  "$ROOMMATED" -c "$STATE_DIR/roommated.toml" user remove swap || rc=1
  [[ $rc -eq 0 && $(grep -c "event=quic_rejected reason=2" "$STATE_DIR/roommated.log") -eq $((before + 2)) ]]
}
[[ $TRANSPORT == quic ]] && check quic.token_of_another_user_refused swapped_tokens_refused

tunnel_ip() { ns "$NS_C" ip -4 -o addr show roommate0 | awk '{print $4}'; }

count_in_log() { grep -c "$1" "$STATE_DIR/roommate.log" || true; }

big_file() {
  local dir=/var/tmp/vpne2e-big
  mkdir -p "$dir"
  if [[ ! -s $dir/1g.sha ]]; then
    head -c $((1024 * 1024 * 1024)) /dev/urandom >"$dir/1g.bin"
    sha256sum <"$dir/1g.bin" | cut -d' ' -f1 >"$dir/1g.sha"
  fi
  ln -sf "$dir/1g.bin" "$WWW/1g.bin"
  cat "$dir/1g.sha"
}

switch_mid_transfer() {
  local want got before cap=$STATE_DIR/rst.pcap
  want=$(big_file)
  before=$(count_in_log 'transport transport=1')
  ns "$NS_C" timeout 300 tcpdump -n -i roommate0 -w "$cap" "tcp[tcpflags] & tcp-rst != 0" >/dev/null 2>&1 &
  local dump=$!
  ns "$NS_C" bash -c "curl -fsS --max-time 280 http://$INTERNET_IP/1g.bin | sha256sum | cut -d' ' -f1 >$STATE_DIR/1g.got" &
  local fetch=$!
  sleep 3
  ns "$NS_I" nft add table inet e2eblock
  ns "$NS_I" nft add chain inet e2eblock blk '{ type filter hook forward priority 0; }'
  ns "$NS_I" nft add rule inet e2eblock blk udp dport 443 drop
  ns "$NS_I" nft add rule inet e2eblock blk udp sport 443 drop
  wait "$fetch" || true
  kill "$dump" 2>/dev/null || true
  wait "$dump" 2>/dev/null || true
  got=$(cat "$STATE_DIR/1g.got")
  local rst after
  rst=$(tcpdump -n -r "$cap" 2>/dev/null | wc -l)
  after=$(count_in_log 'transport transport=1')
  echo "want=$want got=$got rst=$rst ws_switches=$((after - before))"
  [[ $want == "$got" && $rst -eq 0 && $after -gt $before ]]
}

back_to_quic() {
  local before
  before=$(count_in_log 'transport transport=2')
  ns "$NS_I" nft delete table inet e2eblock
  wait_for 300 bash -c "[[ \$(grep -c 'transport transport=2' $STATE_DIR/roommate.log) -gt $before ]]" &&
    carried_by quic
}

ws_drop_resumes() {
  local ip_before ip_after
  ip_before=$(tunnel_ip)
  if [[ ${DIRECT_TLS:-0} -eq 1 ]]; then
    ns "$NS_S" ss -K -t state established '( sport = :443 )' >/dev/null
  else
    kill "$(cat "$STATE_DIR/nginx.pid")"
    sleep 1
    start_nginx
  fi
  wait_for 100 grep -q 'event=session_resumed' "$STATE_DIR/roommated.log" || return 1
  ip_after=$(tunnel_ip)
  echo "before=$ip_before after=$ip_after"
  [[ -n $ip_before && $ip_before == "$ip_after" ]] && fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
}

if [[ $TRANSPORT == quic ]]; then
  check switch.mid_transfer_ws_fallback switch_mid_transfer
  check switch.back_to_quic_when_unblocked back_to_quic
fi
check resume.ws_drop_keeps_ip ws_drop_resumes

resumed_count() { grep -c 'event=session_resumed' "$STATE_DIR/roommated.log" || true; }

move_gateway() {
  local dev=$1 gw=$2 other=$3 before
  before=$(resumed_count)
  ns "$NS_C" ip link set "$dev" up
  ns "$NS_C" ip route replace default via "$gw" dev "$dev"
  ns "$NS_C" ip link set "$other" down
  wait_for 100 bash -c "[[ \$(grep -c 'event=session_resumed' $STATE_DIR/roommated.log) -gt $before ]]"
}

gateway_change_keeps_ip() {
  local ip_before ip_after rc=0
  ip_before=$(tunnel_ip)
  move_gateway eth1 $ISP_CLIENT_IP2 eth0 || rc=1
  ip_after=$(tunnel_ip)
  echo "before=$ip_before after=$ip_after server_via=$(ns "$NS_C" ip route get $SERVER_IP | head -1)"
  [[ $rc -eq 0 && -n $ip_before && $ip_before == "$ip_after" ]] || rc=1
  ns "$NS_C" ip route get $SERVER_IP | grep -q 'dev eth1' || rc=1
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin || rc=1
  move_gateway eth0 $ISP_CLIENT_IP eth1 || rc=1
  ns "$NS_C" ip link set eth1 up
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin || rc=1
  [[ $(tunnel_ip) == "$ip_before" ]] || rc=1
  return $rc
}
check netwatch.gateway_change_keeps_ip gateway_change_keeps_ip

# The device sleeps and its connection dies without a word. SIGCONT is the waking up: the client must find
# out within seconds, and the new connection must then stay (its keep-alive comes after 45 s at the latest).
wakes_after_sleep() {
  local before rc=0
  ns "$NS_I" nft add table inet e2esleep
  ns "$NS_I" nft add chain inet e2esleep blk '{ type filter hook forward priority 0; }'
  ns "$NS_I" nft add rule inet e2esleep blk tcp dport 443 drop
  ns "$NS_I" nft add rule inet e2esleep blk tcp sport 443 drop
  before=$(count_in_log ' disconnected ')
  kill -CONT "$(cat "$STATE_DIR/roommate.pid")"
  wait_for 50 bash -c "[[ \$(grep -c ' disconnected ' $STATE_DIR/roommate.log) -gt $before ]]" || rc=1
  ns "$NS_I" nft delete table inet e2esleep
  wait_for 200 fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin || rc=1
  return $rc
}
if [[ $TRANSPORT == switch ]]; then
  check sleep.dead_connection_noticed_on_waking wakes_after_sleep
  before=$(count_in_log ' disconnected ')
  sleep 47
  check sleep.new_connection_stays bash -c "[[ \$(grep -c ' disconnected ' $STATE_DIR/roommate.log) -eq $before ]]"
  working_connection_kept() {
    kill -CONT "$(cat "$STATE_DIR/roommate.pid")"
    sleep 7
    [[ $(count_in_log ' disconnected ') -eq $before ]]
  }
  check sleep.working_connection_kept_on_waking working_connection_kept
fi

stop_client() {
  kill -TERM "$(cat "$STATE_DIR/roommate.pid")"
  wait_for 50 bash -c "! kill -0 $(cat "$STATE_DIR/roommate.pid") 2>/dev/null"
}
check client.stops_on_sigterm stop_client
check ipv6.released_afterwards ipv6_released
check client.restores_routes bash -c "[[ \$(ip netns exec $NS_C ip route show | wc -l) -eq $ROUTES_BEFORE ]]"
check client.restores_dns bash -c "[[ \"\$(ip netns exec $NS_C cat /etc/resolv.conf | sha256sum)\" == \"$RESOLV_BEFORE\" ]]"
check client.removes_interface expect_fail ns "$NS_C" ip link show roommate0
check client.no_state_left expect_fail test -e "$STATE_DIR/roommate/state"

auth_rejected() {
  write_client_config "$STATE_DIR/bad.toml" "$(head -c32 /dev/urandom | base64 -w0)"
  local rc=0
  ns "$NS_C" timeout 20 "$ROOMMATE" up -c "$STATE_DIR/bad.toml" >"$STATE_DIR/bad.log" 2>&1 || rc=$?
  [[ $rc -eq 3 ]]
}
check client.wrong_secret_exits_3 auth_rejected
check log.server_stats_line wait_for 50 grep -qE 'event=server_stats sessions=1 bytes_in=[1-9].* memory_kb=[1-9]' "$STATE_DIR/roommated.log"
check log.client_stats_line wait_for 50 grep -qE '^[0-9-]+ [0-9:]+ stats received [0-9.]+ MiB, sent' "$STATE_DIR/roommate.log"

# A killed client leaves its changes behind; IPv6 stays blocked until cleanup undoes them.
crash_then_cleanup() {
  start_client
  wait_for 100 ipv6_blocked || return 1
  kill -KILL "$(cat "$STATE_DIR/roommate.pid")"
  sleep 1
  ipv6_blocked || return 1
  ns "$NS_C" "$ROOMMATE" cleanup -c "$STATE_DIR/roommate.toml" && ipv6_released
}
check ipv6.cleanup_after_a_crash crash_then_cleanup

# Streams over WS (quic = false): the WebSocket carries the same HTTP/2 session as REALITY, so TCP flows
# travel as CONNECT streams there too.
if [[ $TRANSPORT == ws ]]; then
  EXTRA_CLIENT_TOML="${EXTRA_CLIENT_TOML:-}
data_path = \"stream\""
  start_client
  start_bg upload-sink-2 "$NS_N" "$NET_HELPER" upload-sink $INTERNET_IP 9001 "$STATE_DIR/upload2.sha"
  check wsdp.tunnel_up wait_for 100 tunnel_up
  check wsdp.http_1m_over_a_stream via_streams
  check wsdp.http_32m fetch_and_hash "$NS_C" http://$INTERNET_IP 32m.bin
  check wsdp.upload_8m upload_to 9001 upload2
  check wsdp.8_parallel_gets parallel_gets
  check wsdp.same_port_again same_port_again
  check wsdp.paused_downloads_leave_room paused_downloads_leave_room
  check wsdp.closed_port_refused refused_fast $INTERNET_IP 81
  check wsdp.blocked_port_refused refused_fast $INTERNET_IP 82
  check wsdp.private_address_refused refused_fast 10.1.2.3 80
  check wsdp.udp_still_packets ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 200 512
  check wsdp.icmp_still_packets ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP
  check wsdp.packet_path_stays_small bash -c "grep -oE 'received [0-9.]+ MiB' '$STATE_DIR/roommate.log' | tail -1 | awk '{exit !(\$2 < 1)}'"
  # Only the ports in the list, for streams (TCP here) and packets (UDP here). The client comes back by itself.
  only_allowed_ports() {
    "$ROOMMATED" -c "$STATE_DIR/roommated.toml" config set tunnel.only_allowed_ports "$1" || return 1
    kill -TERM "$(cat "$STATE_DIR/roommated.pid")"
    wait_for 50 bash -c "! kill -0 $(cat "$STATE_DIR/roommated.pid") 2>/dev/null" || return 1
    start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
    ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
    wait_for 150 ns "$NS_C" curl -fsS --max-time 2 -o /dev/null http://$INTERNET_IP/1m.bin
  }
  start_bg http-other-port "$NS_N" "$NET_HELPER" http-files $INTERNET_IP 83 "$WWW"
  check ports.other_port_open_without_the_list wait_for 50 ns "$NS_C" curl -fsS --max-time 3 -o /dev/null http://$INTERNET_IP:83/1m.bin
  check ports.only_allowed_on only_allowed_ports true
  check ports.web_works fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
  check ports.other_port_refused refused_fast $INTERNET_IP 83
  check ports.other_udp_port_closed expect_fail ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 20 512
  check ports.dns_works ns "$NS_C" bash -c "[[ \$($NET_HELPER resolve site.test) == $INTERNET_IP ]]"
  check ports.ping_works ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP
  check ports.only_allowed_off only_allowed_ports false
  check ports.other_port_open_again ns "$NS_C" curl -fsS --max-time 5 -o /dev/null http://$INTERNET_IP:83/1m.bin
  # Measurement: browser QUIC (HTTP/3, packet path) inside WS's TCP vs TCP on WS streams.
  start_h3_site
  check wsdp.tcp_stream_under_2pct_loss load_under_loss ws-stream tcp
  check wsdp.h3_under_2pct_loss load_under_loss ws-h3 h3
fi

# Streams over QUIC (quic = true): new TCP flows use HTTP/3 CONNECT streams while QUIC carries the
# tunnel and HTTP/2 streams on the WS connection while WS does; a flow keeps the connection it
# started on, so a transport switch does not reset it.
if [[ $TRANSPORT == quic ]]; then
  EXTRA_CLIENT_TOML="${EXTRA_CLIENT_TOML:-}
data_path = \"stream\""
  start_client
  start_bg upload-sink-2 "$NS_N" "$NET_HELPER" upload-sink $INTERNET_IP 9001 "$STATE_DIR/upload2.sha"
  check qsdp.tunnel_up wait_for 100 tunnel_up
  check qsdp.on_quic wait_for 300 grep -q 'transport transport=2' "$STATE_DIR/roommate.log"
  check qsdp.http_1m_over_a_stream via_streams
  check qsdp.http_32m fetch_and_hash "$NS_C" http://$INTERNET_IP 32m.bin
  check qsdp.upload_8m upload_to 9001 upload2
  check qsdp.8_parallel_gets parallel_gets
  check qsdp.same_port_again same_port_again
  check qsdp.paused_downloads_leave_room paused_downloads_leave_room
  check qsdp.closed_port_refused refused_fast $INTERNET_IP 81
  check qsdp.private_address_refused refused_fast 10.1.2.3 80
  check qsdp.udp_still_packets ns "$NS_C" "$NET_HELPER" udp-probe $INTERNET_IP 7 200 512
  check qsdp.icmp_still_packets ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP
  # Measurement: browser QUIC (HTTP/3) inside our QUIC datagrams vs TCP on QUIC streams.
  start_h3_site
  check qsdp.tcp_stream_under_2pct_loss load_under_loss quic-stream tcp
  check qsdp.h3_under_2pct_loss load_under_loss quic-h3 h3
  check qsdp.still_on_quic_after_loss bash -c "grep 'transport transport=' '$STATE_DIR/roommate.log' | tail -1 | grep -q 'transport=2'"
  on_ws_by_streams() {
    ns "$NS_I" nft add table inet e2eblock
    ns "$NS_I" nft add chain inet e2eblock blk '{ type filter hook forward priority 0; }'
    ns "$NS_I" nft add rule inet e2eblock blk udp dport 443 drop
    ns "$NS_I" nft add rule inet e2eblock blk udp sport 443 drop
    wait_for 300 grep -q 'transport transport=1' "$STATE_DIR/roommate.log" || return 1
    sleep 3
    via_streams
  }
  check qsdp.on_ws_new_flows_use_streams on_ws_by_streams
  # A slow download starts on WS; QUIC comes back mid-transfer; the download must finish intact.
  ws_flow_survives_switch() {
    local before want got pid
    before=$(grep -c 'transport transport=2' "$STATE_DIR/roommate.log")
    want=$(grep " 32m.bin\$" "$STATE_DIR/www/SHA256SUMS" | cut -d' ' -f1)
    rm -f "$STATE_DIR/slow.bin"
    ns "$NS_C" curl -fsS --max-time 60 --limit-rate 2M -o "$STATE_DIR/slow.bin" http://$INTERNET_IP/32m.bin &
    pid=$!
    sleep 2
    ns "$NS_I" nft delete table inet e2eblock
    wait_for 300 bash -c "[[ \$(grep -c 'transport transport=2' $STATE_DIR/roommate.log) -gt $before ]]" || return 1
    echo "switched to QUIC while the download ran: $(kill -0 $pid 2>/dev/null && echo yes || echo no)"
    kill -0 $pid 2>/dev/null || return 1
    wait $pid || return 1
    got=$(sha256sum <"$STATE_DIR/slow.bin" | cut -d' ' -f1)
    [[ $want == "$got" ]]
  }
  check qsdp.ws_flow_survives_switch_to_quic ws_flow_survives_switch
  check qsdp.back_on_quic_flows_use_streams via_streams
  # 100 ms there and back, as to another continent: one download must fill the line, not a queue of ours or a
  # buffer on the way. The client connects over that line, so BBR never sees a shorter one.
  fast_over_a_long_way() {
    local pid rc=0 out
    pid=$(cat "$STATE_DIR/roommate.pid")
    kill "$pid"
    wait_for 100 bash -c "! kill -0 $pid" || return 1
    ns "$NS_C" tc qdisc add dev eth0 root netem delay 50ms limit 20000
    ns "$NS_I" tc qdisc add dev c0 root netem delay 50ms limit 20000
    start_client
    wait_for 150 tunnel_up && wait_for 300 grep -q "transport transport=2" "$STATE_DIR/roommate.log" || rc=1
    out=$(ns "$NS_C" curl -s -o /dev/null --max-time 60 -w "%{speed_download}" http://$INTERNET_IP/32m.bin) || rc=1
    ns "$NS_C" tc qdisc del dev eth0 root
    ns "$NS_I" tc qdisc del dev c0 root
    echo "bytes_per_s=$out"
    [[ $rc -eq 0 && ${out%.*} -gt 5000000 ]]
  }
  check qsdp.fast_over_a_long_way fast_over_a_long_way
fi

# Direct WSS: roommated does TLS itself on 443 (DIRECT_TLS=1).
if [[ ${DIRECT_TLS:-0} -eq 1 ]]; then
  cert_serial() {
    ns "$NS_C" timeout 5 openssl s_client -connect $SERVER_IP:443 -servername $SNI </dev/null 2>/dev/null |
      openssl x509 -noout -serial
  }
  stranger_sees_404() {
    local out
    out=$(ns "$NS_C" curl -sS --max-time 5 --cacert "$PKI/ca.crt" --resolve "$SNI:443:$SERVER_IP" -o /dev/null \
      -w '%{http_code} %{http_version}' "https://$SNI/")
    echo "$out"
    [[ $out == "404 1.1" ]]
  }
  check wss.stranger_gets_404_over_http1 stranger_sees_404
  check wss.selftest_passes ns "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml" selftest
  check wss.listener_uses_bbr bash -c "ip netns exec $NS_S ss -tin state established '( sport = :443 )' | grep -q bbr"
  reload_new_cert() {
    local before after
    before=$(cert_serial)
    openssl x509 -req -in "$PKI/server.csr" -CA "$PKI/ca.crt" -CAkey "$PKI/ca.key" -CAcreateserial -days 2 \
      -extfile "$PKI/ext" -out "$PKI/server.crt.new" >/dev/null 2>&1 && mv "$PKI/server.crt.new" "$PKI/server.crt"
    kill -HUP "$(cat "$STATE_DIR/roommated.pid")"
    wait_for 50 grep -q 'event=certificate_reloaded' "$STATE_DIR/roommated.log" || return 1
    after=$(cert_serial)
    echo "before=$before after=$after"
    [[ -n $after && $before != "$after" ]] && fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
  }
  check wss.hup_reloads_certificate_and_keeps_tunnel reload_new_cert
  bad_key_keeps_old() {
    local before
    before=$(cert_serial)
    cp "$PKI/server.key" "$PKI/server.key.good"
    openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$PKI/server.key" 2>/dev/null
    kill -HUP "$(cat "$STATE_DIR/roommated.pid")"
    wait_for 50 grep -q 'event=certificate_reload_failed' "$STATE_DIR/roommated.log"
    local rc=$?
    mv "$PKI/server.key.good" "$PKI/server.key"
    [[ $rc -eq 0 && $(cert_serial) == "$before" ]] && fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
  }
  check wss.mismatched_key_keeps_old_certificate bad_key_keeps_old
fi
