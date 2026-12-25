#!/usr/bin/env bash
set -euo pipefail

SRC=$(cd "$(dirname "$0")/../.." && pwd)
LAB=$SRC/build/lab
USER_HOME=$(eval echo "~${SUDO_USER:-$USER}")
BUILD=${ROOMMATE_BUILD_DIR:-$USER_HOME/b/debug}
ROOMMATED=$BUILD/apps/roommated/roommated
NET_HELPER=$BUILD/tests/e2e/net_helper
PORT=${LAB_PORT:-9443}
POOL=10.67.0.0/24
TUN=vpnlab0
SNI=vpn.test
MODE=${2:-listed}
[[ $MODE == listed || $MODE == full ]] || { echo "mode must be listed or full" >&2; exit 2; }
TRANSPORT=${3:-ws}
[[ $TRANSPORT == ws || $TRANSPORT == reality ]] || { echo "transport must be ws or reality" >&2; exit 2; }
DATA_PATH=${4:-packet}
[[ $DATA_PATH == packet || $DATA_PATH == stream ]] || { echo "data path must be packet or stream" >&2; exit 2; }
[[ $DATA_PATH == packet || $TRANSPORT == reality ]] || { echo "stream needs reality" >&2; exit 2; }
COVER_PORT=9444
SHORT_ID=a1b2c3d4e5f60718
# The lab sites live in their own namespace behind a veth: to roommated they are other hosts, as on a
# real server (the stream filter refuses the server's own addresses).
SITES_NS=labsites
VETH=labv0
SITE_PREFIX=203.0.113.80
SITE_NAME=203.0.113.81
LAB_DNS=203.0.113.53

[[ $(id -u) -eq 0 ]] || { echo "run as root" >&2; exit 2; }


stop_pid() {
  local f=$LAB/$1.pid
  if [[ -f $f ]]; then
    kill "$(cat "$f")" 2>/dev/null || true
    rm -f "$f"
  fi
}

down() {
  stop_pid nginx
  stop_pid roommated
  stop_pid web
  stop_pid dns
  ip link del labnet0 2>/dev/null || true
  ip netns del "$SITES_NS" 2>/dev/null || true
  ip link del "$VETH" 2>/dev/null || true
  nft delete table inet vpnlab 2>/dev/null || true
  echo "lab server stopped"
}

up() {
  down >/dev/null
  mkdir -p "$LAB/pki"
  chmod 755 "$LAB"
  if [[ ! -s $LAB/pki/server.crt ]]; then
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 -subj /CN=lab-ca \
      -keyout "$LAB/pki/ca.key" -out "$LAB/pki/ca.crt" >/dev/null 2>&1
    openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj /CN=$SNI \
      -keyout "$LAB/pki/server.key" -out "$LAB/pki/server.csr" >/dev/null 2>&1
    printf 'subjectAltName=DNS:%s\nextendedKeyUsage=serverAuth\n' "$SNI" >"$LAB/pki/ext"
    openssl x509 -req -in "$LAB/pki/server.csr" -CA "$LAB/pki/ca.crt" -CAkey "$LAB/pki/ca.key" -CAcreateserial \
      -days 30 -extfile "$LAB/pki/ext" -out "$LAB/pki/server.crt" >/dev/null 2>&1
  fi
  chmod 644 "$LAB/pki/ca.crt"
  if [[ ! -s $LAB/secret ]]; then
    head -c32 /dev/urandom | base64 -w0 >"$LAB/secret"
    head -c24 /dev/urandom | base64 -w0 | tr '+/' '-_' >"$LAB/token"
  fi
  local secret token resolver
  secret=$(cat "$LAB/secret")
  token=$(cat "$LAB/token")
  resolver=$LAB_DNS
  ip netns add "$SITES_NS"
  ip link add "$VETH" type veth peer name labv1
  ip link set labv1 netns "$SITES_NS"
  ip addr add 10.254.0.1/30 dev "$VETH"
  ip link set "$VETH" up
  ip netns exec "$SITES_NS" ip link set lo up
  ip netns exec "$SITES_NS" ip addr add 10.254.0.2/30 dev labv1
  ip netns exec "$SITES_NS" ip link set labv1 up
  ip netns exec "$SITES_NS" ip route add default via 10.254.0.1
  for a in $SITE_PREFIX $SITE_NAME $LAB_DNS; do
    ip netns exec "$SITES_NS" ip addr add "$a/32" dev labv1
    ip route add "$a/32" via 10.254.0.2
  done
  mkdir -p "$LAB/www"
  [[ -s $LAB/www/1m.bin ]] || head -c $((1024 * 1024)) /dev/urandom >"$LAB/www/1m.bin"
  echo ok >"$LAB/www/index.html"
  (cd "$LAB/www" && sha256sum 1m.bin >SHA256SUMS)
  ip netns exec "$SITES_NS" "$NET_HELPER" http-files 0.0.0.0 80 "$LAB/www" >"$LAB/web.log" 2>&1 &
  echo $! >"$LAB/web.pid"
  ip netns exec "$SITES_NS" "$NET_HELPER" dns $LAB_DNS name.lab.test=$SITE_NAME other.lab.test=$SITE_NAME \
    >"$LAB/dns.log" 2>&1 &
  echo $! >"$LAB/dns.pid"

  cat >"$LAB/users.toml" <<EOT
[[user]]
id = "lab"
secret = "$secret"
tokens = ["$token"]
EOT
  cat >"$LAB/catalog.toml" <<EOT
version = "1"

[[service]]
id = "lab-name"
name = "Name"
domains = ["name.lab.test"]
prefixes = []

[[service]]
id = "lab-ip"
name = "Address"
domains = []
prefixes = ["$SITE_PREFIX/32"]
EOT
  cat >"$LAB/roommated.toml" <<EOT
[tunnel]
interface = "$TUN"
pool = "$POOL"
mtu = 1280
dns = ["$resolver"]
[websocket]
listen = "127.0.0.1:8180"
[server]
users = "$LAB/users.toml"
[routing]
mode = "$MODE"
catalog = "$LAB/catalog.toml"
resolver = "$resolver"
[log]
level = "debug"
stats_interval_s = 2
EOT
  local pub=""
  if [[ $TRANSPORT == reality ]]; then
    [[ -s $LAB/reality.keys ]] || "$ROOMMATED" --reality-keygen >"$LAB/reality.keys"
    local priv
    priv=$(sed -n 's/^private_key = "\(.*\)"$/\1/p' "$LAB/reality.keys")
    pub=$(sed -n 's/^public_key = "\(.*\)"$/\1/p' "$LAB/reality.keys")
    cat >>"$LAB/roommated.toml" <<EOT
[reality]
listen = "0.0.0.0:$PORT"
target = "127.0.0.1:$COVER_PORT"
server_names = ["$SNI"]
private_key = "$priv"
short_ids = ["$SHORT_ID"]
EOT
  fi
  cat >"$LAB/nginx.conf" <<EOT
worker_processes 1;
pid $LAB/nginx.pid;
error_log $LAB/nginx-error.log warn;
events { worker_connections 256; }
http {
  access_log off;
  map \$http_upgrade \$connection_upgrade { default upgrade; '' close; }
  server {
    listen $( [[ $TRANSPORT == reality ]] && echo "127.0.0.1:$COVER_PORT" || echo "0.0.0.0:$PORT" ) ssl;
    http2 on;
    server_name $SNI;
    ssl_certificate $LAB/pki/server.crt;
    ssl_certificate_key $LAB/pki/server.key;
    ssl_protocols TLSv1.3;
    location = /tunnel {
      proxy_pass http://127.0.0.1:8180;
      proxy_http_version 1.1;
      proxy_set_header Upgrade \$http_upgrade;
      proxy_set_header Connection \$connection_upgrade;
      proxy_buffering off;
      proxy_read_timeout 1d;
      proxy_send_timeout 1d;
    }
    location / { return 404; }
  }
}
EOT
  sysctl -qw net.ipv4.ip_forward=1
  local out
  out=$(ip -4 route show default | awk '{print $5; exit}')
  nft -f - <<EOT
table inet vpnlab {
  chain postrouting {
    type nat hook postrouting priority srcnat;
    ip saddr $POOL oifname { "$out", "$VETH" } masquerade
  }
  chain forward {
    type filter hook forward priority filter;
$( [[ $MODE == full ]] && echo "    ip saddr $POOL oifname != \"$VETH\" drop" )
  }
}
EOT
  nohup "$ROOMMATED" -c "$LAB/roommated.toml" >"$LAB/roommated.log" 2>&1 &
  echo $! >"$LAB/roommated.pid"
  nginx -c "$LAB/nginx.conf"
  local ready=0
  for _ in $(seq 50); do
    if ss -ltn "sport = :$PORT" | grep -q LISTEN && ss -ltn "sport = :8180" | grep -q LISTEN &&
      { [[ $TRANSPORT == ws ]] || ss -ltn "sport = :$COVER_PORT" | grep -q LISTEN; }; then
      ready=1
      break
    fi
    sleep 0.2
  done
  if [[ $ready -eq 0 ]]; then
    echo "roommated did not start; see $LAB/roommated.log" >&2
    down >/dev/null
    exit 1
  fi

  local owner
  owner=$(stat -c %U "$SRC")
  cat >"$LAB/roommate.toml" <<EOT
token = "$token"
secret = "$secret"
$( if [[ $MODE == listed ]]; then printf 'routing = "listed"\nservices = ["lab-name", "lab-ip"]'; else printf 'routing = "full"'; fi )
data_path = "$DATA_PATH"
max_reconnects = 5
EOT
  if [[ $TRANSPORT == reality ]]; then
    cat >>"$LAB/roommate.toml" <<EOT
[reality]
server = "127.0.0.1"
port = $PORT
sni = "$SNI"
public_key = "$pub"
short_id = "$SHORT_ID"
EOT
  else
    cat >>"$LAB/roommate.toml" <<EOT
[websocket]
server = "127.0.0.1"
port = $PORT
sni = "$SNI"
ca_file = "$LAB/pki/ca.crt"
EOT
  fi
  chmod 600 "$LAB/roommate.toml"
  chown "$owner" "$LAB/roommate.toml" 2>/dev/null || true
  echo "lab server up on port $PORT, $MODE mode, $TRANSPORT, $DATA_PATH path (resolver $resolver)"
}

case ${1:-up} in
  up) down >/dev/null; up ;;
  down) down ;;
  *) echo "usage: server.sh up [listed|full] [ws|reality] [packet|stream] | down" >&2; exit 2 ;;
esac
