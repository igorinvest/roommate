source "$HERE/lib.sh"

# The browser extension in a real Chromium, with the relay. The client's network reaches the server and "direct.test",
# but not the internet, so a page of "site.test" can only have come through the server.
for tool in node chromium certutil; do
  command -v $tool >/dev/null || { echo "needs $tool (apt install nodejs chromium libnss3-tools); skipped" >&2; exit 77; }
done

export SSL_CERT_FILE=$PKI/ca.crt
DIRECT_TLS=1
EXTRA_SERVER_TOML="[relay]
enabled = true
[routing]
mode = \"listed\"
catalog = \"$STATE_DIR/catalog.toml\"
ranges = \"$STATE_DIR/ranges.toml\""
DNS_ANSWERS="site.test=$INTERNET_IP www.site.test=$INTERNET_IP other.test=$INTERNET_IP2"
printf '127.0.0.1 localhost\n%s %s\n%s direct.test\n' "$SERVER_IP" "$SNI" "$DOMESTIC_IP" >"/etc/netns/$NS_C/hosts"
# Lookups go to the DNS server above, where they can be seen, and not to a service of this machine.
echo 'hosts: files dns' >"/etc/netns/$NS_C/nsswitch.conf"
cat >"$STATE_DIR/catalog.toml" <<EOT
version = "1"

[[service]]
id = "site"
name = "Site <b>&"
domains = ["site.test"]

[[service]]
id = "other"
name = "Other"
domains = ["other.test"]

[[service]]
id = "off"
name = "Not on by default"
default = false
domains = ["off.test"]
EOT
CONF=$STATE_DIR/roommated.toml
roommated_cli() { ns "$NS_S" "$ROOMMATED" -c "$CONF" "$@"; }
start_server() {
  start_bg roommated "$NS_S" "$ROOMMATED" -c "$CONF"
  wait_for 50 listening "$NS_S" t 443
}
stop_server() {
  kill "$(cat "$STATE_DIR/roommated.pid")" 2>/dev/null || true
  wait_for 50 bash -c "! ip netns exec $NS_S ip link show roommated0"
}

make_pki
# https_site NETNS NAME: a website that says its name and the visitor's address.
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj /CN=site.test -keyout "$PKI/site.key" -out "$PKI/site.csr" >/dev/null 2>&1
openssl x509 -req -in "$PKI/site.csr" -CA "$PKI/ca.crt" -CAkey "$PKI/ca.key" -CAcreateserial -days 2 -out "$PKI/site.crt" \
  -extfile <(echo "subjectAltName=DNS:site.test,DNS:www.site.test,DNS:other.test,DNS:direct.test") >/dev/null 2>&1
https_site() {
  mkdir -p "$STATE_DIR/$2"
  cat >"$STATE_DIR/$2/nginx.conf" <<EOT
worker_processes 1;
pid $STATE_DIR/$2/nginx.pid;
error_log $STATE_DIR/$2/error.log warn;
events { worker_connections 256; }
http {
  access_log $STATE_DIR/$2/access.log;
  server {
    listen 443 ssl;
    ssl_certificate $PKI/site.crt;
    ssl_certificate_key $PKI/site.key;
    default_type text/html;
    location / { return 200 "<body>from \$remote_addr to \$host"; }
  }
}
EOT
  start_bg "$2" "$1" nginx -c "$STATE_DIR/$2/nginx.conf" -g 'daemon off;'
}
https_site "$NS_N" internet-site
https_site "$NS_I" direct-site
start_stack

EXTENSION=$STATE_DIR/extension
sh "$HERE/../../apps/Roommate Browser/build.sh" chrome "$EXTENSION"
mkdir -p "$STATE_DIR/home/.pki/nssdb"
certutil -d "sql:$STATE_DIR/home/.pki/nssdb" -N --empty-password
certutil -d "sql:$STATE_DIR/home/.pki/nssdb" -A -t C,, -n e2e -i "$PKI/ca.crt"
browser_do() { ns "$NS_C" curl -sS --max-time 60 --fail-with-body --data-binary "$1" http://127.0.0.1:9400/; }
start_browser() {
  start_bg chromium "$NS_C" env HOME="$STATE_DIR/home" "$@" node "$HERE/browser.mjs" "$STATE_DIR/profile" "$EXTENSION" 9400
  wait_for 100 browser_do 'return await home()'
}
stop_browser() {
  browser_do 'send("Browser.close"); return ""' || true
  wait_for 50 expect_fail listening "$NS_C" t 9400
}
# says TEXT SCRIPT: the script's result has the text in it.
says() {
  local got
  got=$(browser_do "$2")
  echo "$got"
  [[ $got == *"$1"* ]]
}
opens() { says "from $2 to $1" "return visit('https://$1/')"; }
opens_through_server() { opens "$1" $SERVER_NET_IP; }
opens_directly() { opens "$1" $CLIENT_IP; }
# The page fails, and nothing about it leaves the client except to the server: no connection to the site and no lookup
# of its name. (Chromium itself talks to its maker's servers.)
does_not_open() {
  local cap=$STATE_DIR/around.pcap got seen
  ns "$NS_C" tcpdump -U -n -i eth0 -w "$cap" "net 203.0.113.0/24 or port 53" >/dev/null 2>&1 &
  sleep 1
  got=$(browser_do "return visit('https://$1/')")
  pkill -INT -f "tcpdump .*-w $cap"
  wait $! 2>/dev/null || true
  seen=$(tcpdump -n -r "$cap" 2>/dev/null | grep -E "$1|203\.0\.113\.") || true
  printf '%s\n%s\n' "$got" "$seen"
  [[ $got != *"from "* && -z $seen ]]
}
status_is() { says "$1" 'return window("click(\"#power input\"); click(\"#power input\"); await wait(2500); return text(\"#status\")")'; }
paste_link() { browser_do "return window('document.querySelector(\"#link\").value = \"$1\"; click(\"#add button\"); await wait(2500); return text(\"#error\") + \"|\" + text(\"#status\")')"; }

LINK=$(roommated_cli user relay e2e | sed -n 's/^link = //p')
APP_LINK=$(roommated_cli user link e2e --server $SERVER_IP)
check browser.extension_starts start_browser

direct_before() { opens_directly direct.test; }
check browser.direct_before_a_server_is_added direct_before
wrong_links() {
  local rc=0
  [[ $(paste_link "nonsense" | tee -a /dev/stderr) == "This is not a Roommate link"*"|" ]] || rc=1
  [[ $(paste_link "$APP_LINK" | tee -a /dev/stderr) == "This link is for the Roommate app"*"|" ]] || rc=1
  local other
  other=$(base64 -d <<<"$(tr '_-' '/+' <<<"${LINK#roommate://import/}")===" 2>/dev/null | sed 's/^password = "./password = "_/' | base64 -w0 | tr '/+' '_-' | tr -d =)
  [[ $(paste_link "roommate://import/$other" | tee -a /dev/stderr) == "The server does not accept this link"*"|" ]] || rc=1
  return $rc
}
check browser.wrong_links_say_why wrong_links
right_link() { [[ $(paste_link "$LINK" | tee -a /dev/stderr) == "|On" ]]; }
check browser.link_turns_it_on right_link
check browser.shows_the_servers_list says '["Site <b>&","Other"]' 'return window("return all(\"#services li\").map(e => e.innerText.trim())")'

check browser.site_through_the_server opens_through_server site.test
check browser.subdomain_through_the_server opens_through_server www.site.test
check browser.second_site_through_the_server opens_through_server other.test
check browser.other_sites_directly opens_directly direct.test
check browser.http_becomes_https says "https://site.test/ from $SERVER_NET_IP" "return visit('http://site.test/')"
check browser.http_stays_http_elsewhere says "http://direct.test/1k.bin" "return visit('http://direct.test/SHA256SUMS').then(t => t.replace('SHA256SUMS', '1k.bin'))"

service_off() {
  local rc=0
  browser_do 'return window("click(\"#services li:nth-child(2) input\"); await wait(500)")'
  [[ $(browser_do "return visit('https://other.test/')" | tee -a /dev/stderr) != *from* ]] || rc=1
  opens_through_server site.test || rc=1
  browser_do 'return window("click(\"#services li:nth-child(2) input\"); await wait(500)")'
  opens_through_server other.test || rc=1
  return $rc
}
check browser.service_switched_off_and_on service_off
switch_off() {
  local rc=0
  browser_do 'return window("click(\"#power input\"); await wait(500); return text(\"#status\")")' | grep -q '^Off' || rc=1
  [[ $(browser_do "return visit('https://site.test/')" | tee -a /dev/stderr) != *from* ]] || rc=1
  browser_do 'return window("click(\"#power input\"); await wait(2000); return text(\"#status\")")' | grep -qx On || rc=1
  opens_through_server site.test || rc=1
  return $rc
}
check browser.turned_off_and_on switch_off

stop_server
check browser.nothing_goes_around_when_the_server_is_down does_not_open site.test
check browser.says_the_server_does_not_answer status_is "does not answer"
start_server
check browser.goes_on_after_a_server_restart opens_through_server site.test
check browser.says_it_is_on_again status_is On

roommated_cli user disable e2e >/dev/null 2>&1
check browser.paused_user_gets_nothing does_not_open site.test
check browser.says_the_link_is_not_accepted status_is "does not accept your link"
roommated_cli user enable e2e >/dev/null 2>&1

# Chromium forgets the key when it is closed.
stop_browser
check browser.starts_again start_browser FIRST_PAGE=https://site.test/
first_page() {
  says "from $SERVER_NET_IP to site.test" "await sleep(3000); const t = (await targets()).find(t => t.type === 'page' && t.url.includes('site.test')); return run(await attach(t.targetId), 'document.body.innerText')"
}
check browser.first_page_after_a_restart first_page
check browser.signed_in_after_a_restart opens_through_server other.test

check browser.says_that_private_windows_are_left_out says "Private windows do not use the server" 'return window("return text(\"#private\")")'
private_windows() {
  local rc=0
  # What the user does on Chromium's page of extensions. It starts the extension anew.
  browser_do 'await reopen(); await send("Extensions.loadUnpacked", {path: extension, enableInIncognito: true}); await sleep(2000); return ""' || rc=1
  says "from $SERVER_NET_IP to site.test" 'await window("await chrome.windows.create({incognito: true, url: \"https://site.test/\"})"); await sleep(5000);
    const found = (await targets()).filter(t => t.type === "page" && t.url.includes("site.test"));
    return Promise.all(found.map(async t => run(await attach(t.targetId), "document.body.innerText")))' || rc=1
  [[ -z $(browser_do 'return window("return text(\"#private\")")' | tee -a /dev/stderr) ]] || rc=1
  return $rc
}
check browser.private_windows_once_allowed private_windows

# A server that takes any site.
stop_server
roommated_cli config set routing.mode full >/dev/null
start_server
all_sites() {
  local rc=0
  says "All sites" 'await reopen(); return window("return text(\"#any\")")' || rc=1
  opens_through_server other.test || rc=1
  [[ $(browser_do "return visit('https://direct.test/')" | tee -a /dev/stderr) != *"from $CLIENT_IP"* ]] || rc=1
  says "http://10.9.9.9/" "return visit('http://10.9.9.9/', {wait: 3000}).then(async t => (await window('return (await chrome.declarativeNetRequest.testMatchOutcome({url: \"http://10.9.9.9/\", type: \"main_frame\"})).matchedRules.map(r => r.ruleId)')) + ' http://10.9.9.9/')" || rc=1
  says disable_non_proxied_udp 'return window("return (await chrome.privacy.network.webRTCIPHandlingPolicy.get({})).value")' || rc=1
  return $rc
}
check browser.all_sites all_sites
own_sites() {
  local rc=0
  says '"video" is not the name' 'return window("click(\"#any input[value=no]\"); await wait(500); document.querySelector(\"#own textarea\").value = \"video\"; click(\"#own button\"); await wait(500); return text(\"#error\")")' || rc=1
  browser_do 'return window("document.querySelector(\"#own textarea\").value = \"https://www.site.test/x\"; click(\"#own button\"); await wait(500); return document.querySelector(\"#own textarea\").value")' | grep -qx site.test || rc=1
  opens_through_server site.test || rc=1
  opens_directly direct.test || rc=1
  says default 'return window("return (await chrome.privacy.network.webRTCIPHandlingPolicy.get({})).value")' || rc=1
  return $rc
}
check browser.only_own_sites own_sites

removed() {
  local rc=0
  says '"link":null' 'return window("click(\"#remove\"); await wait(100); click(\"#remove\"); await wait(1000); return (await chrome.storage.local.get(\"state\")).state")' || rc=1
  says '"system' 'return window("const {value, levelOfControl} = await chrome.proxy.settings.get({}); return [value.mode, levelOfControl]")' || rc=1
  says '[]' 'return window("return chrome.declarativeNetRequest.getDynamicRules()")' || rc=1
  opens_directly direct.test || rc=1
  return $rc
}
check browser.removing_leaves_nothing removed
! grep -i 'sanitizer' "$STATE_DIR/roommated.log" || FAILED=$((FAILED + 1))
stop_browser
