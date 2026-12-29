#!/usr/bin/env bash
# Prepares a server and installs Roommate on it: asks a few questions, then builds and installs the package, chooses
# what visitors see, sets the firewall, adds the first user and prints their link. Run it as root from the source:
#
#   sudo tools/install-server.sh
#
# Every question has an option too; see --help. Running it again is safe: it keeps what is already there.
set -Eeuo pipefail

# In braces, so that bash reads all of it first: the file may change while it runs, as with git pull.
{

usage() {
  cat <<'TEXT'
usage: install-server.sh [options]

  --website WHAT      what visitors without a key see:
                        find               a website next to this server, looked for now (the usual choice)
                        NAME               a website you name, such as www.example.com
                        none               no website: "Not Found"
                        beside             the website on this server keeps port 443; Roommate takes another port
                        behind:NAME        the website on this server keeps port 443 and passes the VPN on
  --address ADDRESS   the address or domain name devices connect to
  --user NAME         the first user
  --traffic WHAT      listed (only the services in the server's list) or full (everything)
  --firewall WHAT     on (turn ufw on), add (only add rules to ufw) or off (leave the firewall alone)
  --updates WHAT      on (install security updates by themselves) or off
  --package FILE      install this package instead of building one
  --yes               do not ask: use the options above, and the usual choice for the rest
TEXT
}

say() { printf '%s\n' "$*"; }
title() { printf '\n== %s\n' "$*"; STEP=$*; }
die() { trap - ERR; printf 'error: %s\n' "$*" >&2; exit 1; }
STEP="Checking the server"
trap 'printf "\nStopped at: %s.\nFix the problem above and run the script again: it keeps what is done.\n" "$STEP" >&2' ERR

WEBSITE="" ADDRESS="" NEW_USER="" TRAFFIC="" FIREWALL="" UPDATES="" PACKAGE="" ASK=1
GIVEN=$*
while (($#)); do
  case $1 in
    --help | -h) usage; exit 0 ;;
    --yes) ASK=0; shift; continue ;;
    --website | --address | --user | --traffic | --firewall | --updates | --package) ;;
    *) usage >&2; exit 2 ;;
  esac
  (($# > 1)) && [[ -n $2 ]] || die "$1 needs a value"
  case $1 in
    --website) WEBSITE=$2 ;;
    --address) ADDRESS=$2 ;;
    --user) NEW_USER=$2 ;;
    --traffic) TRAFFIC=$2 ;;
    --firewall) FIREWALL=$2 ;;
    --updates) UPDATES=$2 ;;
    --package) PACKAGE=$2 ;;
  esac
  shift 2
done
[[ -t 0 ]] || ASK=0

# ---- Asking

# ask QUESTION DEFAULT: the answer is in REPLY.
ask() {
  read -r -p "$1${2:+ [$2]}: " REPLY || die "no answer"
  REPLY=${REPLY:-$2}
}
# choose DEFAULT TEXT...: the number is in REPLY.
choose() {
  local default=$1 i=0 text
  shift
  for text in "$@"; do say "  $((++i))) $text"; done
  while :; do
    ask "Your choice" "$default"
    [[ $REPLY =~ ^[0-9]+$ ]] && ((10#$REPLY >= 1 && 10#$REPLY <= $#)) && return
    say "Enter a number from 1 to $#."
  done
}
yes_or_no() {
  while :; do
    ask "$1 (y/n)" "$2"
    case $REPLY in [Yy]*) return 0 ;; [Nn]*) return 1 ;; esac
  done
}

is_address() {
  local n
  [[ $1 =~ ^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$ ]] || return 1
  for n in "${BASH_REMATCH[@]:1}"; do ((10#$n <= 255)) || return 1; done
}
is_name() { [[ ${#1} -le 253 && $1 =~ ^([A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?\.)+[A-Za-z][A-Za-z0-9-]*[A-Za-z0-9]$ ]]; }
is_private() { [[ $1 =~ ^(0|10|127)\.|^192\.168\.|^169\.254\.|^172\.(1[6-9]|2[0-9]|3[01])\.|^100\.(6[4-9]|[7-9][0-9]|1[01][0-9]|12[0-7])\. ]]; }
is_user() { [[ $1 =~ ^[A-Za-z0-9][A-Za-z0-9._-]{0,31}$ ]]; }
ipv4_of() { getent ahostsv4 "$1" | awk '{print $1; exit}' || true; }

# ---- Looking at the server

# The answers of a run that did not finish, for the next one.
ANSWERS=/var/lib/roommate-install.answers
CONFIG=/etc/roommate/server.toml
PORT80=/etc/systemd/system/roommate-port80
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

((EUID == 0)) || die "run it as root: sudo $0"
# shellcheck disable=SC1091
. /etc/os-release
case ${ID:-} in
  debian) ((${VERSION_ID:-0} >= 13)) || die "Debian 13 or newer is needed" ;;
  ubuntu) dpkg --compare-versions "${VERSION_ID:-0}" ge 24.04 || die "Ubuntu 24.04 or newer is needed" ;;
  *) die "Debian 13, Ubuntu 24.04 or newer is needed" ;;
esac
case $(dpkg --print-architecture) in amd64 | arm64) ;; *) die "an x86-64 or ARM64 server is needed" ;; esac
[[ -d /run/systemd/system ]] || die "this system does not run systemd"
[[ -c /dev/net/tun ]] || modprobe tun 2>/dev/null || true
[[ -c /dev/net/tun ]] || die "there is no /dev/net/tun: the provider does not allow VPNs on this kind of server"
if [[ -n $PACKAGE ]]; then
  [[ -f $PACKAGE ]] || die "there is no file $PACKAGE"
  PACKAGE=$(realpath "$PACKAGE")
  [[ $(dpkg-deb -f "$PACKAGE" Package 2>/dev/null) == roommate-server ]] || die "$PACKAGE is not the package roommate-server"
fi

installed() { [[ $(dpkg-query -W -f '${db:Status-Status}' "$1" 2>/dev/null) == installed ]]; }
roommated_get() { roommated config get "$1" | tr -d '"'; }
owner_of() { ss -Htlnp "sport = :$1" | sed -n 's/.*(("\([^"]*\)".*/\1/p' | head -n1; }
taken() { [[ -n $(ss -Htln "sport = :$1") ]]; }
wan() { ip -4 route show default | sed -n 's/.* dev \([^ ]*\).*/\1/p' | head -n1; }

READY=0
if installed roommate-server && [[ -f $CONFIG ]]; then READY=1; fi

CONTINUED=0
if [[ -f $ANSWERS && ( -z $GIVEN || $GIVEN == --yes ) ]]; then
  # shellcheck disable=SC1090
  . "$ANSWERS"
  CONTINUED=1
  if ((READY)) || [[ ! -f $PACKAGE ]]; then PACKAGE=""; fi
fi

WEB_OWNER=
if taken 443; then
  WEB_OWNER=$(owner_of 443)
  WEB_OWNER=${WEB_OWNER:-another program}
fi
[[ $WEB_OWNER == roommated ]] && WEB_OWNER=

# The ports of SSH: from its settings, what it listens on, and the connection this runs over.
ssh_ports() {
  {
    sshd -T 2>/dev/null | awk '$1 == "port" {print $2}' || true
    systemctl show ssh.socket -p Listen 2>/dev/null | grep -oE ':[0-9]+ \(Stream\)' | tr -dc '0-9\n' || true
    ss -Htnp state established | awk '/"sshd/ {sub(/.*:/, "", $3); print $3}' || true
    ss -Htlnp | awk '/"sshd"/ {sub(/.*:/, "", $4); print $4}' || true
    awk '{print $4}' <<<"${SSH_CONNECTION:-}"
  } | grep -E '^[0-9]+$' | sort -nu
}
# What else accepts connections from outside, as PORT/PROTOCOL PROGRAM.
others() {
  local ssh
  ssh=$(ssh_ports || true)
  ss -Htulnp | awk -v ssh="$ssh" '
    BEGIN { n = split(ssh, s, "\n"); for (i = 1; i <= n; ++i) skip[s[i] "/tcp"] = 1
            skip["68/udp"] = skip["546/udp"] = skip["5353/udp"] = skip["5355/udp"] = skip["5355/tcp"] = 1 }
    { port = $5; sub(/.*:/, "", port); at = $5; sub(/:[0-9]+$/, "", at)
      if (at ~ /^127\./ || at ~ /^\[::1\]/ || at ~ /%lo$/ || at ~ /^\[?fe80/) next
      who = $7; sub(/^[^"]*"/, "", who); sub(/".*/, "", who); if (who == "") who = "unknown"
      key = port "/" $1
      if (who == "roommated" || key in skip) next
      skip[key] = 1; print key, who }'
}
ufw_on() { command -v ufw >/dev/null && ufw status | grep -q '^Status: active'; }
# Another firewall, or a program such as Docker that keeps rules of its own.
other_firewall() {
  # What ufw leaves when it is turned off does not count.
  command -v nft >/dev/null && nft list ruleset 2>/dev/null | awk '
    /^table / { ours = $3 == "roommated"; next }
    ours || /^[ \t]*(chain .*\{|\}|#.*)?$/ || (/^[ \t]*type .* hook / && !/policy drop/) || / jump ufw6?-/ { next }
    { found = 1 }
    END { exit !found }'
}
OTHERS=$(others)
[[ ! -f $PORT80.socket ]] || OTHERS=$(grep -v '^80/tcp' <<<"$OTHERS" || true)

# ---- The questions

# The answers of an earlier run were checked then.
if ((!CONTINUED)); then
  [[ -z $ADDRESS ]] || is_address "$ADDRESS" || is_name "$ADDRESS" || die "--address: not an IPv4 address or a name: $ADDRESS"
  [[ -z $NEW_USER ]] || is_user "$NEW_USER" || die "--user: use letters, digits, dots, dashes and underscores, 32 at most"
  case $TRAFFIC in '' | listed | full) ;; *) die "--traffic: listed or full" ;; esac
  case $FIREWALL in '' | on | add | off) ;; *) die "--firewall: on, add or off" ;; esac
  case $UPDATES in '' | on | off) ;; *) die "--updates: on or off" ;; esac
  case $WEBSITE in
    '' | find | none | beside) ;;
    behind:*) is_name "${WEBSITE#behind:}" || die "--website behind:NAME needs your website's name" ;;
    *) is_name "$WEBSITE" || die "--website: not a website's name: $WEBSITE" ;;
  esac
fi
[[ $FIREWALL != add ]] || ufw_on || die "--firewall add: ufw is not turned on here"
if ((!READY)) && [[ -z $PACKAGE ]]; then
  [[ -f $ROOT/CMakeLists.txt && -f $ROOT/third_party/boringssl/CMakeLists.txt ]] ||
    die "the source is not complete here: clone it with --recursive, or give a package with --package"
  # A server sold with 2 GB shows a little less.
  memory=$(awk '/^MemTotal/ {print int($2 / 1024)}' /proc/meminfo)
  free=$(df -Pm /var/tmp | awk 'NR == 2 {print $4}')
  ((memory >= 1800)) || die "building needs 2 GB of memory, and this server has $memory MB: build the package on another machine and give it with --package"
  ((free >= 3072)) || die "building needs 3 GB of free disk space, and this server has $free MB: build the package on another machine and give it with --package"
fi

say "Roommate VPN: server setup"
if ((CONTINUED)); then
  say "An earlier run did not finish. This one goes on with the same answers."
elif ((ASK)); then
  say "A few questions first. Nothing changes until you have confirmed. Press Enter for the choice in brackets."
fi

if [[ -z $WEBSITE ]] && ((READY)); then
  WEBSITE=keep
elif [[ -z $WEBSITE ]] && ((!ASK)); then
  if [[ -n $WEB_OWNER ]]; then WEBSITE=beside; else WEBSITE="find"; fi
elif [[ -z $WEBSITE ]]; then
  title "Website"
  if [[ -n $WEB_OWNER ]]; then
    say "Port 443 is used by $WEB_OWNER, so this server seems to have a website already. It stays as it is."
    choose 1 \
      "Roommate takes another port, such as 8443, and shows your website there too. Nothing for you to do." \
      "Roommate stays behind your website, so devices use port 443 as well. You add about ten lines to the web server's settings; the script shows them." \
      "Stop here. I will free port 443 first."
    case $REPLY in
      1) WEBSITE=beside ;;
      2)
        while :; do
          ask "Your website's name" ""
          is_name "$REPLY" && break
          say "Enter a name such as www.example.com."
        done
        WEBSITE=behind:$REPLY
        ;;
      3) say "Nothing was changed."; exit 0 ;;
    esac
  else
    say "Whoever opens this server without a key sees a website. Which one?"
    choose 1 \
      "Find one next to this server. This asks up to 253 neighbouring addresses for their website, one a second, and takes up to 10 minutes. Some providers may not like it." \
      "One that I name: your own on another server, or any other that is hosted near this one." \
      "None. Visitors see \"Not Found\", and a certificate that no public authority issued."
    case $REPLY in
      1) WEBSITE="find" ;;
      2)
        say "Networks your devices are on can read this name. If your own website should not be linked to the VPN, name another."
        while :; do
          ask "The website's name" ""
          is_name "$REPLY" && break
          say "Enter a name such as www.example.com."
        done
        WEBSITE=$REPLY
        ;;
      3) WEBSITE=none ;;
    esac
  fi
fi
case $WEBSITE in
  beside | behind:*) [[ -n $WEB_OWNER ]] || die "--website $WEBSITE: there is no website on port 443 of this server" ;;
  keep) ;;
  *) [[ -z $WEB_OWNER ]] || die "port 443 is used by $WEB_OWNER: choose --website beside or --website behind:NAME" ;;
esac

# Someone is here already, and nobody is added.
if ((READY)) && [[ -z $NEW_USER && -n $(roommated user list 2>/dev/null) ]]; then NEW_USER=-; fi
if [[ -z $ADDRESS && $NEW_USER == - && $WEBSITE != find ]]; then
  ADDRESS=ADDRESS
elif [[ -z $ADDRESS ]]; then
  guess=$(ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n1)
  [[ -n $guess ]] && ! is_private "$guess" || guess=
  [[ $WEBSITE != behind:* ]] || guess=${WEBSITE#behind:}
  if ((ASK)); then
    title "Address"
    say "The address devices connect to: this server's public IPv4 address, or a domain name that points to it."
    [[ -n $guess ]] || say "This server has only a private address. Its public one is on your provider's page."
    while :; do
      ask "Address" "$guess"
      ADDRESS=$REPLY
      if is_address "$ADDRESS" || is_name "$ADDRESS"; then break; fi
      say "Enter an address such as 203.0.113.5, or a name such as vpn.example.com."
    done
  else
    [[ -n $guess ]] || die "this server has only a private address: give its public one with --address"
    ADDRESS=$guess
  fi
fi
PUBLIC_IP=$ADDRESS
[[ $ADDRESS != ADDRESS ]] || PUBLIC_IP=-
[[ $PUBLIC_IP == - ]] || is_address "$PUBLIC_IP" || PUBLIC_IP=$(ipv4_of "$ADDRESS")
[[ -n $PUBLIC_IP ]] || say "Note: $ADDRESS has no IPv4 address in DNS yet. Devices cannot connect until it points to this server."

if [[ -z $NEW_USER ]]; then
  if ((ASK)); then
    title "First user"
    say "Each person has a name and a link of their own."
    while :; do
      ask "Name" "me"
      is_user "$REPLY" && break
      say "Use letters, digits, dots, dashes and underscores, 32 at most."
    done
    NEW_USER=$REPLY
  else
    NEW_USER=me
  fi
fi

if [[ -z $TRAFFIC ]]; then
  if ((READY)); then
    TRAFFIC=keep
  elif ((ASK)); then
    title "Traffic"
    say "What goes through the VPN? You can change it later."
    choose 1 "Only the services in this server's list. It starts with a few examples; you add your own." \
      "Everything. Devices can still choose to send only some apps, on Android."
    if ((REPLY == 1)); then TRAFFIC=listed; else TRAFFIC=full; fi
  else
    TRAFFIC=listed
  fi
fi

if [[ -z $FIREWALL ]]; then
  if ufw_on; then
    FIREWALL=add
    if ((ASK)); then
      title "Firewall"
      yes_or_no "The firewall ufw is on. Add the rules Roommate needs?" y || FIREWALL=off
    fi
  elif other_firewall; then
    FIREWALL=off
    say ""
    say "This server has firewall rules that are not ufw's. The script leaves them alone and tells you which ports to open."
  else
    FIREWALL=on
    if ((ASK)); then
      title "Firewall"
      say "No firewall is on. The script can turn on ufw, so that only SSH and Roommate can be reached from outside."
      if [[ -n $OTHERS ]]; then
        say "These programs accept connections now, and stay reachable:"
        sed 's/^/  /' <<<"$OTHERS"
      fi
      yes_or_no "Turn it on?" y || FIREWALL=off
    fi
  fi
fi

if [[ -z $UPDATES ]]; then
  UPDATES=on
  if ((ASK)); then
    title "Updates"
    yes_or_no "Let the server install security updates by itself?" y || UPDATES=off
  fi
fi

title "What the script will do"
if ((READY)) && [[ -z $PACKAGE ]]; then
  say "- Keep the Roommate that is installed."
elif [[ -n $PACKAGE ]]; then
  say "- Install $PACKAGE."
else
  say "- Build Roommate here, which can take from several minutes to an hour, and install it."
fi
case $WEBSITE in
  keep) say "- Keep what visitors see." ;;
  find) say "- Look for a website next to this server, and show it on port 443." ;;
  none) say "- Show no website. Devices use port 443." ;;
  beside) say "- Leave your website on port 443, and give Roommate another port." ;;
  behind:*) say "- Put Roommate behind your website ${WEBSITE#behind:}, once you have changed the web server's settings." ;;
  *) say "- Show $WEBSITE on port 443." ;;
esac
case $TRAFFIC in
  listed) say "- Send only the services in the server's list through the VPN." ;;
  full) say "- Send everything through the VPN." ;;
esac
case $FIREWALL in
  on) say "- Turn on the firewall (ufw)${OTHERS:+, and keep the other programs reachable}." ;;
  add) say "- Add Roommate's rules to the firewall (ufw)." ;;
  off) say "- Leave the firewall alone." ;;
esac
[[ $UPDATES == off ]] || say "- Turn on automatic security updates."
say "- Keep the clock right."
[[ $NEW_USER == - ]] || say "- Add the user $NEW_USER, who connects to $ADDRESS."
if ((ASK)); then
  say ""
  yes_or_no "Go ahead?" y || {
    rm -f "$ANSWERS"
    say "Nothing was changed. Run the script again to answer anew."
    exit 0
  }
fi
(umask 077 && declare -p WEBSITE ADDRESS NEW_USER TRAFFIC FIREWALL UPDATES PACKAGE >"$ANSWERS")

# ---- The work

export DEBIAN_FRONTEND=noninteractive NEEDRESTART_MODE=a
apt_get() { apt-get -o DPkg::Lock::Timeout=600 -o Dpkg::Options::=--force-confold -y "$@" >>"$LOG" 2>&1 || { tail -n 15 "$LOG" >&2; return 1; }; }
LOG=/var/log/roommate-install.log
: >"$LOG"
chmod 600 "$LOG"

title "System"
if command -v cloud-init >/dev/null; then
  timeout 600 cloud-init status --wait >/dev/null 2>&1 || true
fi
say "Reading the package lists."
apt_get update
apt_get install ca-certificates iproute2
if [[ $(timedatectl show -p NTP --value) != yes ]]; then
  timedatectl set-ntp true 2>/dev/null || { apt_get install systemd-timesyncd && timedatectl set-ntp true; }
  say "Turned on clock synchronization."
fi
if [[ $UPDATES == on ]]; then
  apt_get install unattended-upgrades
  if [[ ! -e /etc/apt/apt.conf.d/20auto-upgrades ]]; then
    printf 'APT::Periodic::Update-Package-Lists "1";\nAPT::Periodic::Unattended-Upgrade "1";\n' >/etc/apt/apt.conf.d/20auto-upgrades
  fi
  say "Security updates install by themselves."
fi

BUILD=/var/tmp/roommate-build
drop_build() {
  rm -rf "$BUILD"
}
# Removes the packages the build brought, but never one that something else needs.
drop_tools() {
  local gone
  [[ -n $1 ]] || return 0
  # shellcheck disable=SC2086
  gone=$(apt-get -s purge $1 2>/dev/null | awk '$1 == "Purg" || $1 == "Remv" {print $2}' | sort -u)
  if [[ -n $(comm -13 <(tr ' ' '\n' <<<"$1" | sort -u) <(printf '%s\n' "$gone")) ]]; then
    say "Left the build tools installed: other packages need them."
    return 0
  fi
  # shellcheck disable=SC2086
  apt_get purge $1
}
packages() { dpkg-query -W -f '${db:Status-Status} ${Package}\n' | awk '$1 == "installed" {print $2}' | sort -u; }

if [[ -z $PACKAGE ]] && ((!READY)); then
  title "Building Roommate"
  drop_build
  trap drop_build EXIT
  before=$(packages)
  # The code needs clang 19. Ubuntu 24.04 has it too, but its usual one is older.
  clang=clang
  version=$(apt-cache show clang | sed -n 's/^Version: \([0-9]*:\)*\([0-9]*\).*/\2/p' | sort -n | tail -n1)
  ((${version:-0} >= 19)) || clang="clang-19"
  apt_get install git cmake "$clang" patch dpkg-dev
  added=$(comm -13 <(printf '%s\n' "$before") <(packages) | tr '\n' ' ')
  jobs=$((memory / 1500))
  ((jobs >= 1)) || jobs=1
  ((jobs <= $(nproc))) || jobs=$(nproc)
  say "Compiling with $jobs at a time. The details are in $LOG."
  {
    cmake -S "$ROOT" --preset release -B "$BUILD" -DCMAKE_C_COMPILER="$clang" \
      -DCMAKE_CXX_COMPILER="${clang/clang/clang++}" -DROOMMATE_BUILD_CLI=OFF -DROOMMATE_BUILD_APP_SERVICE=OFF \
      -DROOMMATE_BUILD_MANAGER=OFF &&
      cmake --build "$BUILD" -j "$jobs" &&
      (cd "$BUILD" && cpack)
  } >>"$LOG" 2>&1 || { grep -E '(error|Error|ERROR)\b' "$LOG" | head -n 8 >&2; tail -n 4 "$LOG" >&2; false; }
  PACKAGE=$(ls "$BUILD"/roommate-server_*.deb)
  chmod 755 "$BUILD"
fi

if [[ -n $PACKAGE ]]; then
  title "Installing Roommate"
  apt_get install --reinstall "$PACKAGE"
  say "Installed."
  if [[ -e $BUILD ]]; then
    drop_build
    drop_tools "$added"
    say "Removed the build and its tools."
  fi
fi
[[ -f $CONFIG ]] || die "$CONFIG was not made; see $LOG"

title "Website"
changes=()
SITE=
FOUND=/var/lib/roommated/found-websites
if [[ $WEBSITE == find ]]; then
  if [[ -s $FOUND ]]; then
    say "Using the websites found before."
  elif [[ -z $PUBLIC_IP ]] || is_private "$PUBLIC_IP"; then
    say "The public address is not known, so there is nowhere to look."
  else
    roommated --reality-find "$PUBLIC_IP" >"$FOUND.new" || true
    mv "$FOUND.new" "$FOUND"
  fi
  SITE=$(head -n1 "$FOUND" 2>/dev/null || true)
  if [[ -n $SITE ]]; then
    say "Chose $SITE."
    [[ $(wc -l <"$FOUND") -lt 2 ]] || say "Also suitable: $(tail -n +2 "$FOUND" | paste -sd ' ')"
  else
    say "Found no suitable website here."
    if ((ASK)); then
      if ((READY)); then none="keep what visitors see now"; else none="go on without"; fi
      while :; do
        ask "Name a website, or press Enter to $none" ""
        if [[ -z $REPLY ]] || is_name "$REPLY"; then break; fi
      done
      SITE=$REPLY
    fi
    if [[ -z $SITE ]]; then
      if ((READY)); then WEBSITE=keep; else say "Going on without a website."; fi
      say "To choose one later: $0 --website www.example.com"
    fi
  fi
elif is_name "$WEBSITE"; then
  SITE=$WEBSITE
fi
while [[ -n $SITE ]]; do
  if report=$(roommated --reality-check "$SITE"); then break; fi
  say "$SITE does not suit well:"
  grep -E '^(WARN|FAIL)' <<<"$report" | sed 's/^/  /' || true
  if ((!ASK)); then
    grep -q '^FAIL' <<<"$report" && die "$SITE cannot be used: name another with --website"
    say "Using it all the same, because it was named."
    break
  fi
  ask "Name another website, or Enter to use this one" "$SITE"
  [[ $REPLY != "$SITE" ]] || break
  if is_name "$REPLY"; then SITE=$REPLY; fi
done

case $WEBSITE in
  keep | beside) ;;
  behind:*)
    changes+=(quic.enabled false websocket.domain "${WEBSITE#behind:}" websocket.certificate web-server
      websocket.enabled true reality.enabled false)
    ;;
  *)
    if [[ -n $SITE ]]; then
      changes+=(websocket.enabled false quic.enabled false reality.target "$SITE:443" reality.server_names ""
        reality.listen 0.0.0.0:443 reality.enabled true)
    elif ((READY)); then
      changes+=(reality.enabled false websocket.enabled true websocket.certificate roommate
        websocket.address 0.0.0.0:443 quic.enabled true quic.listen 0.0.0.0:443)
    fi
    ;;
esac
[[ $TRAFFIC == keep ]] || changes+=(routing.mode "$TRAFFIC")
if ((${#changes[@]})); then
  said=$(roommated config set "${changes[@]}" 2>&1) || { printf '%s\n' "$said" >&2; false; }
  printf '%s\n' "$said" >>"$LOG"
  # On a new server nobody has a link yet.
  if ((READY)) && grep -q "new import link" <<<"$said"; then
    say "People who are here already may need a new link: sudo roommated user link NAME --server $ADDRESS"
  fi
fi
if [[ $WEBSITE == behind:* ]]; then
  path=$(roommated_get websocket.path)
  say ""
  say "Add this to the settings of ${WEBSITE#behind:} in your web server, then reload it."
  if [[ $WEB_OWNER == caddy ]]; then
    printf '\n%s\n' "    handle $path {
        reverse_proxy unix//run/roommated/ws.sock {
            flush_interval -1
        }
    }"
  else
    printf '\n%s\n' "    location = $path {
        proxy_pass http://unix:/run/roommated/ws.sock:;
        proxy_http_version 1.1;
        proxy_set_header Upgrade \$http_upgrade;
        proxy_set_header Connection \"upgrade\";
        proxy_set_header X-Real-IP \$remote_addr;
        proxy_buffering off;
        proxy_read_timeout 1d;
        proxy_send_timeout 1d;
    }"
    [[ $WEB_OWNER == nginx ]] || say "These lines are for nginx; the server guide has them for Caddy."
  fi
  say ""
  if ((ASK)); then read -r -p "Press Enter when it is done. " _; fi
fi
case $WEBSITE in
  keep) say "What visitors see stays as it is." ;;
  none) say "Visitors see \"Not Found\"." ;;
  beside)
    if [[ $(roommated_get reality.enabled) == true ]]; then
      say "Visitors to Roommate's port see your website $(roommated_get reality.server_names | tr -d '[]') too."
    else
      say "Your website could not be shown on Roommate's port, so visitors there see \"Not Found\"."
    fi
    ;;
esac
roommated restart 2>>"$LOG" || { tail -n 5 "$LOG" >&2; false; }
for _ in {1..40}; do
  if systemctl is-active -q roommated && [[ -S /run/roommated/control.sock ]]; then break; fi
  sleep 0.5
done
systemctl is-active -q roommated || { journalctl -u roommated -n 15 --no-pager >&2; false; }

# The website answers on port 80 too, so this server should.
REALITY=$(roommated_get reality.enabled)
listen=$(roommated_get reality.listen)
target=$(roommated_get reality.target)
site80=${target%:*}
if [[ $REALITY == true && ${listen##*:} == 443 ]] && is_name "$site80" &&
  { [[ -f $PORT80.socket ]] || ! taken 80; } &&
  timeout 6 bash -c 'exec 3<>"/dev/tcp/$1/80" && printf "HEAD / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n" "$1" >&3 && read -r line <&3 && [[ $line == HTTP/* ]]' _ "$site80" 2>/dev/null; then
  cat >"$PORT80.socket" <<TEXT
[Unit]
Description=Port 80, passed on to the website that Roommate shows

[Socket]
ListenStream=0.0.0.0:80

[Install]
WantedBy=sockets.target
TEXT
  cat >"$PORT80.service" <<TEXT
[Unit]
Description=Passes port 80 on to $site80
Requires=roommate-port80.socket

[Service]
ExecStart=/usr/lib/systemd/systemd-socket-proxyd --connections-max=256 --exit-idle-time=60 $site80:80
DynamicUser=yes
ProtectSystem=strict
ProtectHome=yes
PrivateDevices=yes
NoNewPrivileges=yes
RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX
TEXT
  systemctl daemon-reload
  systemctl enable -q roommate-port80.socket
  systemctl stop roommate-port80.socket roommate-port80.service
  systemctl start roommate-port80.socket
  say "Port 80 leads to $site80 as well."
elif [[ -f $PORT80.socket ]]; then
  systemctl disable -q --now roommate-port80.socket
  systemctl stop roommate-port80.service
  rm -f "$PORT80.socket" "$PORT80.service"
  systemctl daemon-reload
fi

# ---- Ports and the firewall

ports=()
if [[ $REALITY == true ]]; then ports+=("${listen##*:}/tcp"); fi
if [[ $(roommated_get websocket.enabled) == true ]]; then
  if [[ $(roommated_get websocket.certificate) == web-server ]]; then
    ports+=(443/tcp)
  else
    at=$(roommated_get websocket.address)
    ports+=("${at##*:}/tcp")
  fi
fi
if [[ $(roommated_get quic.enabled) == true ]]; then
  at=$(roommated_get quic.listen)
  ports+=("${at##*:}/udp")
fi
[[ ! -f $PORT80.socket ]] || ports+=(80/tcp)

if [[ $FIREWALL != off ]]; then
  title "Firewall"
  apt_get install ufw
  if [[ $FIREWALL == on ]]; then
    ssh=$(ssh_ports || true)
    [[ -n $ssh ]] || die "the port of SSH is not known, and turning the firewall on could lock you out: use --firewall off"
    for p in $ssh; do ufw allow "$p/tcp" comment SSH >/dev/null; done
    while read -r p who; do
      [[ -z $p ]] || ufw allow "$p" comment "$who" >/dev/null
    done <<<"$OTHERS"
  fi
  for p in "${ports[@]}"; do ufw allow "$p" comment "Roommate VPN" >/dev/null; done
  read -r vpn _ < <(roommated --net-params)
  ufw route allow in on "$vpn" out on "$(wan)" comment "Roommate VPN" >/dev/null
  if [[ $FIREWALL == on ]]; then ufw --force enable >/dev/null; fi
  ufw status | sed 's/^/  /'
fi

# ---- The user, and checks

if [[ $NEW_USER != - ]]; then
  title "User"
  if roommated user list | cut -f1 | grep -qxF -- "$NEW_USER"; then
    say "$NEW_USER is there already."
  else
    roommated user add "$NEW_USER" --server "$ADDRESS" >/dev/null 2>>"$LOG"
    say "Added $NEW_USER."
  fi
fi

title "Checking"
problems=0
if [[ $WEBSITE == behind:* ]] && ((!ASK)); then
  say "Not checked yet: change the web server first, then run: sudo roommated selftest"
elif ! roommated selftest; then
  problems=1
fi
if [[ $REALITY == true ]] && is_name "$site80"; then
  report=$(roommated --reality-check "127.0.0.1:${listen##*:}" "$site80" || true)
  if grep -q '^ok .*certificate valid' <<<"$report"; then
    say "A visitor without a key gets $site80."
  else
    say "A visitor without a key does not get $site80."
    problems=1
  fi
fi

title "Done"
rm -f "$ANSWERS"
if [[ $NEW_USER != - ]]; then
  say "The link of $NEW_USER. It holds their secret: send it over a private channel."
  say ""
  roommated user link "$NEW_USER" --server "$ADDRESS"
  say ""
fi
say "What is left for you:"
say "- If your provider has a firewall of its own, open there: ${ports[*]}."
[[ $FIREWALL != off ]] || say "- Open the same ports in this server's firewall, if it has one, and let traffic pass from $(roommated --net-params | cut -d' ' -f1) to $(wan)."
[[ -z $SITE ]] || say "- Open https://$SITE where your devices will be. If it does not open there, choose another website."
[[ $WEBSITE != behind:* ]] || say "- After you change the web server, run: sudo roommated selftest"
if [[ $(sshd -T 2>/dev/null | awk '$1 == "passwordauthentication" {print $2}') == yes ]]; then
  say "- SSH accepts passwords. A key is safer: add yours, check that it works, then turn passwords off."
fi
[[ ! -e /run/reboot-required ]] || say "- Restart the server: an update needs it."
say "- To add people: sudo roommated user add NAME --server $ADDRESS"
if ((problems)); then
  printf '\nA check failed; see above.\n' >&2
  exit 1
fi
exit 0
}
