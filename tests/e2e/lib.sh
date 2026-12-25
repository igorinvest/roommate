ROOMMATED=$BUILD/apps/roommated/roommated
ROOMMATE=$BUILD/apps/roommate/roommate
PKI=$STATE_DIR/pki
SNI=vpn.test

make_pki() {
  mkdir -p "$PKI"
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 2 -subj /CN=e2e-ca \
    -keyout "$PKI/ca.key" -out "$PKI/ca.crt" >/dev/null 2>&1
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj /CN=$SNI \
    -keyout "$PKI/server.key" -out "$PKI/server.csr" >/dev/null 2>&1
  printf 'subjectAltName=DNS:%s\nextendedKeyUsage=serverAuth\n' "$SNI" >"$PKI/ext"
  openssl x509 -req -in "$PKI/server.csr" -CA "$PKI/ca.crt" -CAkey "$PKI/ca.key" -CAcreateserial -days 2 \
    -extfile "$PKI/ext" -out "$PKI/server.crt" >/dev/null 2>&1
}

start_nginx() {
  mkdir -p "$STATE_DIR/nginx"
  cat >"$STATE_DIR/nginx/nginx.conf" <<EOF
worker_processes 1;
pid $STATE_DIR/nginx/nginx.pid;
error_log $STATE_DIR/nginx/error.log warn;
events { worker_connections 256; }
http {
  access_log off;
  map \$http_upgrade \$connection_upgrade { default upgrade; '' close; }
  server {
    listen $SERVER_IP:443 ssl;
    server_name $SNI;
    ssl_certificate $PKI/server.crt;
    ssl_certificate_key $PKI/server.key;
    ssl_protocols TLSv1.3;
    location = /tunnel {
      proxy_pass $( [[ ${FRONT_UNIX:-0} -eq 1 ]] && echo "http://unix:$STATE_DIR/ws.sock:" || echo http://127.0.0.1:8080 );
      proxy_http_version 1.1;
      proxy_set_header Upgrade \$http_upgrade;
      proxy_set_header Connection \$connection_upgrade;
      proxy_set_header X-Real-IP \$remote_addr;
      proxy_buffering off;
      proxy_read_timeout 1d;
      proxy_send_timeout 1d;
    }
    location / { return 404; }
  }
}
EOF
  start_bg nginx "$NS_S" nginx -c "$STATE_DIR/nginx/nginx.conf" -g 'daemon off;'
}

COVER_IP=203.0.113.20
COVER=www.cover.test

# The cover site for REALITY: nginx with TLS 1.3 and HTTP/2 on $COVER_IP, certificate from the e2e CA.
make_cover() {
  ns "$NS_N" ip addr add $COVER_IP/24 dev eth0
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj /CN=$COVER \
    -keyout "$PKI/cover.key" -out "$PKI/cover.csr" >/dev/null 2>&1
  printf 'subjectAltName=DNS:%s\nextendedKeyUsage=serverAuth\n' "$COVER" >"$PKI/cover.ext"
  openssl x509 -req -in "$PKI/cover.csr" -CA "$PKI/ca.crt" -CAkey "$PKI/ca.key" -CAcreateserial -days 2 \
    -extfile "$PKI/cover.ext" -out "$PKI/cover.crt" >/dev/null 2>&1
  mkdir -p "$STATE_DIR/cover/www"
  echo cover-ok >"$STATE_DIR/cover/www/index.html"
  cat >"$STATE_DIR/cover/nginx.conf" <<CONF
worker_processes 1;
pid $STATE_DIR/cover/nginx.pid;
error_log $STATE_DIR/cover/error.log warn;
events { worker_connections 256; }
http {
  access_log off;
  server {
    listen $COVER_IP:443 ssl;
    http2 on;
    server_name $COVER;
    ssl_certificate $PKI/cover.crt;
    ssl_certificate_key $PKI/cover.key;
    ssl_protocols TLSv1.2 TLSv1.3;
    root $STATE_DIR/cover/www;
  }
}
CONF
  start_bg cover "$NS_N" nginx -c "$STATE_DIR/cover/nginx.conf" -g 'daemon off;'
}

SECRET=$(head -c32 /dev/urandom | base64 -w0)
TOKEN=$(head -c24 /dev/urandom | base64 -w0 | tr '+/' '-_')

# DIRECT_TLS=1: no nginx; roommated does TLS for WS itself on $SERVER_IP:443.
front_toml() {
  if [[ ${DIRECT_TLS:-0} -eq 1 ]]; then
    printf 'certificate = "files"\naddress = "%s:443"\ncert = "%s"\nkey = "%s"\ndomain = "%s"\n' "$SERVER_IP" "$PKI/server.crt" "$PKI/server.key" "$SNI"
  elif [[ ${FRONT_UNIX:-0} -eq 1 ]]; then
    printf 'listen = "unix:%s/ws.sock"\ncertificate = "web-server"\ncert = "%s"\nkey = "%s"\n' "$STATE_DIR" "$PKI/server.crt" "$PKI/server.key"
  else
    printf 'listen = "127.0.0.1:8080"\ncertificate = "web-server"\ncert = "%s"\nkey = "%s"\n' "$PKI/server.crt" "$PKI/server.key"
  fi
}

write_server_config() {
  cat >"$STATE_DIR/users.toml" <<EOF
[[user]]
id = "e2e"
secret = "$SECRET"
tokens = ["$TOKEN"]
EOF
  cat >"$STATE_DIR/roommated.toml" <<EOF
[tunnel]
interface = "roommated0"
pool = "10.66.0.0/24"
mtu = 1280
dns = ["$RESOLVER_IP"]
${EXTRA_TUNNEL_TOML:-}
[websocket]
$(front_toml)
[quic]
listen = "$SERVER_IP:443"
retry_min_s = 3
[server]
users = "$STATE_DIR/users.toml"
control = "$STATE_DIR/control.sock"
usage = "$STATE_DIR/usage.toml"
certificate = "$STATE_DIR/certificate.pem"
[log]
level = "debug"
format = "kv"
stats_interval_s = 2
$([[ ${EXTRA_SERVER_TOML:-} == *"[routing]"* ]] || printf '[routing]\nmode = "full"')
${EXTRA_SERVER_TOML:-}
EOF
}

# The way in: CLIENT_REALITY has the [reality] keys; without it, WebSocket (and QUIC when tested).
client_way_toml() {
  if [[ -n ${CLIENT_REALITY:-} ]]; then
    printf '[reality]\nserver = "%s"\nsni = "%s"\n%s\n' "$SERVER_IP" "$CLIENT_SNI" "$CLIENT_REALITY"
  else
    printf '[websocket]\nserver = "%s"\nsni = "%s"\nca_file = "%s"\nquic = %s\n' "$SERVER_IP" "$SNI" "$PKI/ca.crt" \
      "$([[ $TRANSPORT == quic ]] && echo true || echo false)"
  fi
}

write_client_config() {
  local file=$1 secret=$2
  cat >"$file" <<EOF
token = "$TOKEN"
secret = "$secret"
interface = "roommate0"
state_file = "$STATE_DIR/roommate/state"
max_reconnects = ${MAX_RECONNECTS:-2}
stats_interval_s = 2
$([[ ${EXTRA_CLIENT_TOML:-} == *"routing ="* ]] || echo 'routing = "full"')
$([[ ${EXTRA_CLIENT_TOML:-} == *"data_path ="* ]] || echo 'data_path = "packet"')
${EXTRA_CLIENT_TOML:-}
$(client_way_toml)
EOF
  chmod 600 "$file"
}

wait_for() {
  local tries=$1
  shift
  for _ in $(seq "$tries"); do
    "$@" >/dev/null 2>&1 && return 0
    sleep 0.2
  done
  return 1
}

tunnel_up() { ns "$NS_C" ip -4 addr show roommate0 | grep -q 'inet 10.66.0.'; }

# The client's network with IPv6 of its own, which the tunnel does not carry.
give_ipv6() {
  ns "$NS_C" sysctl -qw net.ipv6.conf.all.disable_ipv6=0 net.ipv6.conf.eth0.disable_ipv6=0
  ns "$NS_C" ip addr add 2001:db8:1::2/64 dev eth0 nodad
  ns "$NS_C" ip -6 route add default via 2001:db8:1::1
  # The gateway is not there; with a fixed address a packet to it is sent, and no_leak sees it.
  ns "$NS_C" ip -6 neigh replace 2001:db8:1::1 lladdr 02:00:00:00:00:01 dev eth0 nud permanent
}
ipv6_direct() { ns "$NS_C" ip -6 route get 2001:db8:2::1 | grep -q 'dev eth0'; }
ipv6_blocked() { ! ns "$NS_C" ip -6 route get 2001:db8:2::1; }
ipv6_released() { ! ns "$NS_C" ip -6 route show | grep -q unreachable; }

route_count() { ns "$NS_C" ip route show | wc -l; }

start_stack() {
  [[ -f $PKI/ca.crt ]] || make_pki
  write_server_config
  # HOST_TUNING=bbr or bbr+lowat: the server host's TCP settings (they apply to nginx too).
  case ${HOST_TUNING:-} in
    bbr) ns "$NS_S" sysctl -qw net.ipv4.tcp_congestion_control=bbr ;;
    bbr+lowat) ns "$NS_S" sysctl -qw net.ipv4.tcp_congestion_control=bbr net.ipv4.tcp_notsent_lowat=131072 ;;
  esac
  [[ ${FRONT_NGINX:-1} -eq 1 && ${DIRECT_TLS:-0} -ne 1 ]] && start_nginx
  start_bg http-dns "$NS_N" "$NET_HELPER" dns $RESOLVER_IP ${DNS_ANSWERS:-site.test=$INTERNET_IP}
  start_bg udp-echo "$NS_N" "$NET_HELPER" udp-echo $INTERNET_IP 7
  start_bg upload-sink "$NS_N" "$NET_HELPER" upload-sink $INTERNET_IP 9000 "$STATE_DIR/upload.sha"
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$STATE_DIR/roommated.toml"
  ns "$NS_S" sh "$HERE/../../packaging/lib/net-setup" roommated0 10.66.0.0/24
  # Something on the server host that clients must not reach.
  start_bg host-service "$NS_S" "$NET_HELPER" http-files 0.0.0.0 2222 "$STATE_DIR"
  if [[ ${DIRECT_TLS:-0} -eq 1 ]]; then
    wait_for 50 listening "$NS_S" t 443
  elif [[ ${FRONT_UNIX:-0} -eq 1 ]]; then
    wait_for 50 test -S "$STATE_DIR/ws.sock"
  else
    wait_for 50 listening "$NS_S" t 8080
  fi
}

start_client() {
  mkdir -p "$STATE_DIR/roommate"
  write_client_config "$STATE_DIR/roommate.toml" "$SECRET"
  start_bg roommate "$NS_C" "$ROOMMATE" up -c "$STATE_DIR/roommate.toml" -v
}

# Stream data path helpers.
stream_count() { grep -oE ' streams=[0-9]+' "$STATE_DIR/roommated.log" | tail -1 | cut -d= -f2; }
# A 1 MiB GET that the server counts as a stream.
via_streams() {
  local before
  before=$(stream_count)
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin || return 1
  wait_for 50 bash -c "[[ \$(grep -oE ' streams=[0-9]+' '$STATE_DIR/roommated.log' | tail -1 | cut -d= -f2) -gt ${before:-0} ]]"
}
# Nothing leaves the client during a download and a ping but the tunnel to the server's port 443.
# PROTO: the carrier's protocols, "tcp" or "(tcp or udp)".
# Nothing but the tunnel leaves the client. What a host says on its own link is not counted: ARP, and for IPv6
# link-local multicast (ff02::/16), which no router forwards.
no_leak() {
  local proto=$1 cap=$STATE_DIR/leak.pcap seen
  ns "$NS_C" timeout 6 tcpdump -n -i eth0 -w "$cap" "not arp and not (ip6 and dst net ff02::/16)" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin
  ns "$NS_C" ping -c2 -i0.2 $INTERNET_IP >/dev/null
  ns "$NS_C" curl -s --max-time 2 -o /dev/null "http://[2001:db8:2::1]/" || true
  wait $dump || true
  seen=$(tcpdump -n -r "$cap" "not ($proto and host $SERVER_IP and port 443)" 2>/dev/null)
  echo "$seen"
  [[ -z $seen ]]
}
# 8 MiB to an upload sink on PORT that writes its hash to $STATE_DIR/NAME.sha.
upload_to() {
  local port=$1 name=$2
  rm -f "$STATE_DIR/$name.sha"
  ns "$NS_C" bash -c "head -c 8388608 /dev/urandom | tee $STATE_DIR/$name.bin | nc -N $INTERNET_IP $port" &&
    wait_for 50 test -s "$STATE_DIR/$name.sha" &&
    [[ $(sha256sum <"$STATE_DIR/$name.bin" | cut -d' ' -f1) == $(cat "$STATE_DIR/$name.sha") ]]
}
parallel_gets() {
  local i pids=() rc=0
  for i in 1 2 3 4 5 6 7 8; do
    fetch_and_hash "$NS_C" http://$INTERNET_IP 1m.bin &
    pids+=($!)
  done
  for i in "${pids[@]}"; do wait "$i" || rc=1; done
  return $rc
}
# An app may use a port again at once. nc waits for the server to close first, so ours is the side that remembers
# the connection.
same_port_again() {
  local i got
  for i in 1 2 3; do
    got=$(ns "$NS_C" bash -c "printf 'GET /1k.bin HTTP/1.0\r\nHost: probe\r\n\r\n' | timeout 5 nc -p 20000 $INTERNET_IP 80 | wc -c")
    echo "bytes=$got"
    [[ $got -gt 1024 ]] || return 1
  done
}
# 150 downloads that their apps stopped reading (paused videos) must not hold up anything else.
paused_downloads_leave_room() {
  local rc=0 holder
  rm -f "$STATE_DIR/hold.out"
  ns "$NS_C" "$NET_HELPER" hold $INTERNET_IP 80 /32m.bin 150 60 >"$STATE_DIR/hold.out" 2>&1 &
  holder=$!
  wait_for 50 grep -q holding "$STATE_DIR/hold.out" || rc=1
  sleep 3
  fetch_and_hash "$NS_C" http://$INTERNET_IP 8m.bin || rc=1
  ns "$NS_C" ping -c3 -i0.2 -W2 $INTERNET_IP || rc=1
  kill $(ip netns pids "$NS_C" | xargs -r ps -o pid=,args= -p | awk '/net_helper hold/ {print $1}') || rc=1
  wait $holder 2>/dev/null
  return $rc
}
# A refused CONNECT reaches the app as a RST to its SYN: connect() fails at once instead of hanging.
refused_fast() {
  local start rc=0
  start=$(date +%s%N)
  ns "$NS_C" timeout 8 "$NET_HELPER" connect "$1" "$2" >"$STATE_DIR/refused.out" 2>&1 || rc=$?
  local ms=$((($(date +%s%N) - start) / 1000000))
  echo "rc=$rc ms=$ms $(tail -1 "$STATE_DIR/refused.out")"
  [[ $rc -ne 0 && $ms -lt 3000 ]] && grep -qx refused "$STATE_DIR/refused.out"
}

# Download speed (bytes/s) of 32m.bin under 25 ms each way and 2 % loss on the client's link; saved
# as $STATE_DIR/NAME.speed. The carrier uses BBR, which keeps its smallest RTT for 10 s: right after
# the switch from a sub-millisecond link it would size its window for that RTT. A real path never
# changes like that, so wait out the window and warm up before measuring.
speed_under_loss() { load_under_loss "$1" tcp; }
# Same as speed_under_loss, for KIND tcp (curl, HTTP/1.1) or h3 (HTTP/3 over QUIC, UDP, as browsers
# fetch from big sites; served by start_h3_site). Also pings through the tunnel during the download:
# NAME.rtt holds the median and 90th percentile in ms, the delay other traffic sees under that load.
load_under_loss() {
  local name=$1 kind=$2 speed out rc=0 want got
  ns "$NS_C" tc qdisc add dev eth0 root netem delay 25ms loss 2%
  ns "$NS_I" tc qdisc add dev c0 root netem delay 25ms loss 2%
  sleep 11
  if [[ $kind == h3 ]]; then
    ns "$NS_C" "$NET_HELPER" h3-get $INTERNET_IP 8443 /1m.bin 60 >/dev/null 2>&1 || true
  else
    ns "$NS_C" curl -s -o /dev/null --max-time 60 http://$INTERNET_IP/1m.bin || true
  fi
  ns "$NS_C" ping -n -i 0.2 -w 300 $INTERNET_IP >"$STATE_DIR/$name.ping" 2>&1 &
  local pinger=$!
  if [[ $kind == h3 ]]; then
    out=$(ns "$NS_C" "$NET_HELPER" h3-get $INTERNET_IP 8443 /32m.bin 240 2>&1) || rc=$?
    echo "$out"
    want=$(grep " 32m.bin\$" "$STATE_DIR/www/SHA256SUMS" | cut -d' ' -f1)
    got=$(grep -oE 'sha256=[0-9a-f]+' <<<"$out" | cut -d= -f2)
    [[ $want == "$got" ]] || rc=1
    speed=$(grep -oE 'bytes_per_s=[0-9]+' <<<"$out" | cut -d= -f2)
  else
    speed=$(ns "$NS_C" curl -s -o /dev/null --max-time 240 -w '%{speed_download}' http://$INTERNET_IP/32m.bin) || rc=$?
  fi
  pkill -INT -f "ping -n -i 0.2 -w 300 $INTERNET_IP" 2>/dev/null
  wait $pinger 2>/dev/null
  ns "$NS_C" tc qdisc del dev eth0 root
  ns "$NS_I" tc qdisc del dev c0 root
  local rtt
  rtt=$(grep -oE 'time=[0-9.]+' "$STATE_DIR/$name.ping" | cut -d= -f2 | sort -n |
    awk '{ v[NR] = $1 } END { if (NR) printf "%.0f %.0f", v[int(NR * 0.5) + (NR == 1)], v[int(NR * 0.9) + (NR == 1)] }')
  echo "$name bytes_per_s=${speed:-0} rtt_p50_p90_ms=${rtt:-none}"
  echo "${speed:-0}" >"$STATE_DIR/$name.speed"
  echo "$rtt" >"$STATE_DIR/$name.rtt"
  [[ $rc -eq 0 ]]
}
# HTTP/3 (and HTTP/1.1 over TLS) for www on $INTERNET_IP:8443, in the internet namespace.
start_h3_site() {
  mkdir -p "$STATE_DIR/h3"
  cat >"$STATE_DIR/h3/nginx.conf" <<EOF
worker_processes 1;
pid $STATE_DIR/h3/nginx.pid;
error_log $STATE_DIR/h3/error.log warn;
events { worker_connections 256; }
http {
  access_log off;
  server {
    listen $INTERNET_IP:8443 quic reuseport;
    listen $INTERNET_IP:8443 ssl;
    http3 on;
    ssl_certificate $PKI/server.crt;
    ssl_certificate_key $PKI/server.key;
    ssl_protocols TLSv1.3;
    root $STATE_DIR/www;
  }
}
EOF
  start_bg h3-site "$NS_N" nginx -c "$STATE_DIR/h3/nginx.conf" -g 'daemon off;'
}
# Client-to-server packets that carry data during a 32 MiB download; saved as $STATE_DIR/NAME.up.
# In packet mode these are mostly the app's TCP ACKs riding the tunnel.
upstream_during_download() {
  local name=$1 cap=$STATE_DIR/$1-up.pcap n
  ns "$NS_C" timeout 90 tcpdump -n -i eth0 -w "$cap" \
    "tcp and dst host $SERVER_IP and dst port 443 and (ip[2:2] - ((ip[0]&0xf)<<2) - ((tcp[12]&0xf0)>>2)) > 0" >/dev/null 2>&1 &
  local dump=$!
  sleep 1
  local rc=0
  fetch_and_hash "$NS_C" http://$INTERNET_IP 32m.bin || rc=1
  sleep 1
  pkill -INT -f "tcpdump .*-w $cap" 2>/dev/null
  wait $dump 2>/dev/null
  [[ $rc -eq 0 ]] || return 1
  n=$(tcpdump -n -r "$cap" 2>/dev/null | wc -l)
  echo "$name upstream_data_packets=$n"
  echo "$n" >"$STATE_DIR/$name.up"
  [[ $n -gt 0 ]]
}
