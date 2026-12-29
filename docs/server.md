# Server

This guide sets up a Roommate VPN server on a Linux machine, usually a rented VPS. You build the program from source and install it. The server then runs with settings that work without a domain or a website of your own; you add users, and change what you want.

You can manage the server in two ways, and use both:

| | **On the server** | **From the Roommate app** |
|---|---|---|
| How | Log in over SSH and use the `roommated` commands. | On your Mac, iPhone or iPad, open **Servers** and choose **Add Server**. The app connects to the server over SSH. |
| You need | A root shell on the server. | The package installed on the server, and the app's SSH key in the server's `~/.ssh/authorized_keys` (the app shows the line to add). |

The app is built from source: see [Roommate for macOS and iOS](../apps/Roommate%20Swift/README.md).

## Requirements

- Debian 13 or Ubuntu 24.04 (or newer), on x86-64 or ARM64.
- 2 GB of memory and 3 GB of free disk space to build Roommate on the server. A server that installs a [package built elsewhere](packages.md) can be smaller.
- A public IPv4 address.
- Root access over SSH.
- For REALITY: a correct system clock. The server refuses a device whose clock differs from its own by more than 2 minutes, so that a recorded connection cannot be used again later. Most servers set their clock by themselves; `timedatectl` shows "System clock synchronized: yes". If not, run `sudo timedatectl set-ntp true`.
- For some ways to connect: a domain name that points to the server, with a certificate for it (see [Choose how clients connect](#3-choose-how-clients-connect-optional)).

## Install with the script

On a server that you have just rented, one script does steps 1 and 2 below for you. It asks a few questions, shows what it will do, and changes nothing until you agree.

```sh
sudo apt install git
git clone --recursive https://github.com/igorinvest/roommate roommate
cd roommate
sudo tools/install-server.sh
```

| It asks | You can choose |
|---|---|
| **Website:** what visitors without a key see | A website next to your server, which the script finds; one that you name, such as your own on another server; or none |
| **Your existing website,** if this server has one on port 443 | Roommate takes another port and shows your site there too; or it stays behind your site, so that devices also use port 443. The script does not edit your web server's settings; for the second choice it shows the lines to add. |
| **Address** | The server's public address, or a domain name that points to it |
| **First user** | A name |
| **Traffic** | Only the services in the server's list, or everything |
| **Firewall** | Turn on `ufw` with only SSH, Roommate and what is already reachable; or leave it alone |
| **Updates** | Let the server install security updates by itself |

It then builds and installs Roommate, checks the result and prints the first user's import link. Building takes from several minutes to an hour, depending on the server. It needs 2 GB of memory and 3 GB of free disk space, and the script removes the build tools at the end. On a smaller server, [build the package](packages.md) on another machine, copy it and `tools/install-server.sh` to the server, and add `--package FILE`.

> [!NOTE]
> To find a website, the script asks up to 253 addresses next to your server for theirs: one connection each, one a second. Some providers may take this for unwanted scanning. If you are not sure, name a website yourself.

If the script stops, fix what it says and run it again: it continues with the same answers. When it is finished, you can run it again to change something, for example `sudo tools/install-server.sh --website www.example.com`. To run it without questions, use its options: `tools/install-server.sh --help`.

Then go on with [step 3](#3-choose-how-clients-connect-optional), if you want to change how clients connect. To do everything yourself, start here:

## 1. Build and install

These steps build on the server itself. To build the package on another machine and copy it over, see [Build packages](packages.md).

Install the build tools. The build is tested on Debian 13 with these packages:

```sh
sudo apt install git cmake clang patch
```

The code needs clang 19 or newer. On Ubuntu 24.04, install `clang-19` instead of `clang`, and add `-DCMAKE_C_COMPILER=clang-19 -DCMAKE_CXX_COMPILER=clang++-19` to the first `cmake` command below.

Get the source with its libraries, build it, and make the packages:

```sh
git clone --recursive https://github.com/igorinvest/roommate roommate
cd roommate
cmake --preset release
cmake --build build/release -j "$(getconf _NPROCESSORS_ONLN)"
cd build/release && cpack
```

This makes the server package, `roommate-server_*.deb`, in `build/release`. Install it:

```sh
sudo apt install ./roommate-server_*.deb
```

This installs the `roommated` program and a systemd service of the same name, makes the configuration in `/etc/roommate/`, and starts the service.

The configuration is made by `roommated setup`, which the installer runs. It asks nothing. It makes the files that are missing and never changes a file that is there, nor your web server, firewall or other programs:

| File | Contents |
|---|---|
| `/etc/roommate/server.toml` | The settings, with a new REALITY key, a secret tunnel path, and an address range for clients that no network on the machine uses. |
| `/etc/roommate/users.toml` | The users. Empty at first. |
| `/etc/roommate/catalog.toml` | The [services](configuration.md#services) that go through the VPN. |

If one of them is lost, `sudo roommated setup` makes it again. A new `server.toml` has new keys, so every user then needs a new link.

How clients connect at first depends on port 443:

| Setup finds | A new server starts with |
|---|---|
| Port 443 is free | WebSocket on TCP port 443, with a certificate that Roommate makes, and QUIC on UDP port 443. |
| One HTTPS website on port 443 that suits REALITY | REALITY on port 8443, with that website in front. Anyone without a key sees your website there too. Your web server is not changed. |
| Anything else on port 443 | WebSocket and QUIC on port 8443, with a certificate that Roommate makes. |

If port 8443 is taken as well, setup uses the next free one of 2053, 2083, 2087 and 2096.

When it is done, setup prints what it did and why, and what it advises you to do. You can see the port later with `sudo roommated status`, or in the app under **Website**.

> [!TIP]
> Some networks allow only port 443. If your server uses another port because a web server has 443, consider [moving the web server](#your-own-website-with-the-vpn-in-front-of-it).

With REALITY, networks your users are on can read the website's name when they connect. If your site should not be linked to the VPN, [choose another website](#another-website).

At first, only the services in the catalog go through the VPN.

## 2. Add the first user

```sh
sudo roommated user add alice --server 198.51.100.10
```

Use your server's address. The command prints the client configuration and an import link that holds the same configuration. Send one of them to the user over a private channel: it contains their secret. They add it in the [Roommate app](../apps/Roommate%20Swift/README.md).

Then check the server:

```sh
sudo roommated status
sudo roommated selftest
```

## 3. Choose how clients connect (optional)

You can skip this step: the server already accepts clients. What you choose here is what other people see when they open your server's address or look at its traffic.

Clients connect over **REALITY**, which hides the server behind a website, or over **WebSocket**, an ordinary HTTPS connection that stays open. **QUIC** is the same tunnel over HTTP/3 on UDP; WebSocket clients try it on their own and go back when it does not get through. [Ways in, compared](../WAYS-IN.md) lists the differences. Browsers can also connect without the app, over the [relay](#let-browsers-connect-without-the-app), next to any of these.

These are alternatives. Choose one, or keep what the server has:

| What visitors see | Clients use | What you need |
|---|---|---|
| **Another website** that you pick, for example a large site hosted near your server. Anyone without a key is passed on to that site. | REALITY; WebSocket and QUIC too, on another port | Nothing. |
| **Nothing** (how a new server starts): "404 Not Found" for everything but the secret path. With a certificate that Roommate makes, a stranger can see that no public authority issued it. | WebSocket, QUIC | Nothing. With your own domain and certificate, it looks like an ordinary HTTPS server. |
| **Your own website**, with the VPN behind it on a secret path. | WebSocket, QUIC | A website on this server with an HTTPS certificate, and a change in your web server that you make. |
| **Your own website**, with the VPN in front of it. Anyone without a key is passed on to your site. | REALITY, and WebSocket if you want it | The same, with your web server moved to a local port. Without moving it, Roommate can do this on another port, such as 8443. |

In the app, choose this in the server's **Website** settings. On the server, go to the heading below for the one you chose, and follow its steps in their order. Each `roommated config set` checks the change before it saves it, for example that the other website answers and suits REALITY. Nothing takes effect until the last step, `sudo roommated restart`.

Users who cannot connect any more after the change need a new link; `config set` names them.

### Another website

Choose this when you have no website on this server and want visitors to see one. You need no domain.

REALITY and WebSocket cannot share a port. On a new server WebSocket and QUIC have port 443, so they move first. Below, `WEBSITE` is the site's name, such as `www.example.com`; clients use the same name.

1. See whether the website is suitable:

   ```sh
   roommated --reality-check WEBSITE
   ```

2. Move WebSocket and QUIC to another port:

   ```sh
   sudo roommated config set websocket.address 0.0.0.0:8443
   sudo roommated config set quic.listen 0.0.0.0:8443
   ```

3. Choose the website, and turn REALITY on:

   ```sh
   sudo roommated config set reality.target WEBSITE
   sudo roommated config set reality.enabled true
   ```

4. Run `sudo roommated restart`.

To choose another website later, only `reality.target` changes.

WebSocket and QUIC do not show the website, so turn them off if nobody needs them, and restart:

```sh
sudo roommated config set quic.enabled false
sudo roommated config set websocket.enabled false
```

### Nothing

A new server starts this way: devices connect with WebSocket and QUIC on port 443. To go back to it from another website:

1. Turn REALITY off, which frees port 443:

   ```sh
   sudo roommated config set reality.enabled false
   ```

2. Give the port to WebSocket and QUIC:

   ```sh
   sudo roommated config set websocket.address 0.0.0.0:443
   sudo roommated config set quic.listen 0.0.0.0:443
   ```

3. Run `sudo roommated restart`.

### Nothing, with your own certificate

Choose this when you have a domain and a certificate for it, but no website to show.

Start from [Nothing](#nothing), as on a new server.

1. Send the certificate (full chain) and its key to the server:

   ```sh
   cat fullchain.pem privkey.pem | sudo roommated config import-certificate
   ```

2. Set the domain, and use the certificate:

   ```sh
   sudo roommated config set websocket.domain vpn.example.com
   sudo roommated config set websocket.certificate files
   ```

3. Run `sudo roommated restart`.

Roommate keeps a copy. After the certificate is renewed, repeat steps 1 and 3; for Let's Encrypt, put them in a script in `/etc/letsencrypt/renewal-hooks/deploy/`. If no public authority vouches for the certificate, links carry its fingerprint, and clients accept only that one.

### Your own website, with the VPN behind it

Choose this when a website already runs on this server and its web server should stay on port 443. Devices then use port 443 too, and visitors see your site as before. Without a website here, skip it.

Your web server keeps port 443 and passes one secret path on to Roommate.

1. Turn QUIC off for now, then tell Roommate your website's name, and that your web server has the certificate:

   ```sh
   sudo roommated config set quic.enabled false
   sudo roommated config set websocket.domain example.com
   sudo roommated config set websocket.certificate web-server
   ```

2. Turn WebSocket on, then REALITY off:

   ```sh
   sudo roommated config set websocket.enabled true
   sudo roommated config set reality.enabled false
   ```

3. Print your secret path:

   ```sh
   sudo roommated config get websocket.path
   ```

4. Add that path to your web server, as shown below. Roommate does not edit its files. The app shows these lines ready to copy, with your path in them.
5. Run `sudo roommated restart`, then reload the web server.

For nginx, inside the site's `server` block for HTTPS:

```nginx
location = /SECRET_PATH {
    proxy_pass http://unix:/run/roommated/ws.sock:;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_set_header X-Real-IP $remote_addr;
    proxy_buffering off;
    proxy_read_timeout 1d;
    proxy_send_timeout 1d;
}
```

For Caddy, inside the site's block:

```
handle /SECRET_PATH {
    reverse_proxy unix//run/roommated/ws.sock {
        flush_interval -1
    }
}
```

To use QUIC as well, run `sudo roommated config set quic.enabled true` once the steps above are done, and restart. For QUIC, Roommate needs the website's certificate too. It finds it in nginx, Caddy or Let's Encrypt, keeps a copy it can read, and checks daily for a renewed one (`roommated-certificate.timer`). If it finds none, QUIC cannot be turned on; name the files yourself in `websocket.cert` and `websocket.key`.

### Your own website, with the VPN in front of it

Choose this when a website already runs on this server, you want devices to use REALITY on port 443, and you can move the web server to a local port.

Roommate takes port 443 and passes visitors on to your web server. If setup put Roommate on another port beside your website, this moves it to port 443.

1. Change your web server to serve the site over HTTPS on a local port, for example `listen 127.0.0.1:9443 ssl;` in nginx, and reload it. From now until step 4 the site cannot be reached.
2. Point REALITY to it. These two settings belong together:

   ```sh
   sudo roommated config set reality.target 127.0.0.1:9443 reality.server_names example.com
   ```

3. Give REALITY port 443:

   ```sh
   sudo roommated config set reality.listen 0.0.0.0:443
   ```

4. Run `sudo roommated restart`.

Your web server then sees every visitor as coming from `127.0.0.1`. To let clients use WebSocket as well, over the same port 443, set it up as in "with the VPN behind it", but leave REALITY on.

### Let browsers connect without the app

The relay lets a browser, or another program that supports an HTTPS proxy with a password, open websites through the server. It carries websites but no calls, and only for the program that uses it. It is off on a new server.

You need a domain that points to the server and a certificate for it from a public authority, such as Let's Encrypt. If the server does not have them yet, set them up first: [with your own certificate](#nothing-with-your-own-certificate) or [behind your own website](#your-own-website-with-the-vpn-behind-it). If only REALITY is on, steps 1 and 2 of the first one are enough: WebSocket can stay off.

1. Turn the relay on:

   ```sh
   sudo roommated config set relay.enabled true
   ```

   If something is missing, this changes nothing and says what.

2. See which port it uses:

   ```sh
   sudo roommated config get websocket.address
   ```

   The relay shares the port of WebSocket. If the server had none, step 1 chose a free one, such as 8443. Allow it in your [firewall](#firewall).

3. Run `sudo roommated restart`.
4. Print what a user needs:

   ```sh
   sudo roommated user relay alice
   ```

   The last line is a link for the [Chrome extension](../apps/Roommate%20Browser/README.md), which does the rest. Send it over a private channel, like an import link: whoever has it can use the server as that user.

**Other programs** need the values above the link: the proxy's address, a user name, a password and a sign-in host. For example, from another machine:

```sh
curl --proxy-http2 --proxy https://vpn.example.com:443 --proxy-user USER:PASSWORD https://www.example.org
```

The server does not ask strangers for a password, because that would show that it is a proxy. It asks only when a program wants to reach the **sign-in host**, a secret name that exists only for this. So a program either sends the password with its first request, as `curl` does, or opens the sign-in host once and is asked then. A program that does neither gets "400 Bad Request".

With `routing.mode = "listed"`, the relay opens only the services that are on by default in the [catalog](configuration.md#services). The extension gets that list from the server and sends nothing else to it.

Keep the certificate up to date: when it runs out, browsers stop connecting. The log warns when fewer than 14 days are left.

## 4. Users

Each user has a name and a secret. Manage them with `roommated user`:

| Command | Does |
|---|---|
| `sudo roommated user add NAME --server ADDRESS` | Adds a user and prints their client configuration and import link. |
| `sudo roommated user config NAME --server ADDRESS` | Prints the client configuration again. |
| `sudo roommated user link NAME --server ADDRESS` | Prints the import link again. |
| `sudo roommated user relay NAME` | Prints the user's link and values for the [relay](#let-browsers-connect-without-the-app). |
| `sudo roommated user list` | Lists users. |
| `sudo roommated user disable NAME` / `enable NAME` | Turns a user off or on without deleting them. |
| `sudo roommated user remove NAME` | Deletes a user. |

`ADDRESS` is the address or domain name clients connect to. When `websocket.domain` is set, `--server` can be left out: that domain is used. A user's configuration says who they are and holds one way in, for the first connection: REALITY when it is on, otherwise the WebSocket. Add `--via reality` or `--via ws` to choose it. When a client connects, or the app's settings are opened with the VPN off, the server tells it every way in that is on; the user then picks one in the app (**Connection**).

Each command applies its change at once; other users stay connected. `disable` and `remove` also disconnect that user straight away, and their client cannot connect again.

## 5. Change things later

Change settings with `roommated config`, or in the app:

| Command | Does |
|---|---|
| `roommated config keys` | Lists every setting with its type, meaning and default. |
| `sudo roommated config get KEY` | Prints a setting, for example `sudo roommated config get tunnel.mtu`. |
| `sudo roommated config set KEY VALUE` | Changes a setting. Separate list items with commas: `sudo roommated config set tunnel.dns 1.1.1.1,9.9.9.9`. To change several together, add more pairs: `config set KEY VALUE KEY VALUE`. |
| `sudo roommated config unset KEY` | Removes a setting, so its default applies. |

`set` and `unset` check the whole configuration first; if the result is not valid, they change nothing. They keep your comments. Apply the change with `sudo roommated restart`, which checks the configuration and then restarts the service (or starts it, if it is stopped).

Some settings are part of how clients reach the server: `reality.listen`, `reality.server_names`, `reality.private_key`, `reality.short_ids`, `reality.shaping`, `websocket.domain`, `websocket.path`, `websocket.certificate`, `websocket.address`, `websocket.cert` and `websocket.listen`. When you change them, `set` names the users who may need a new import link. A client that can still connect another way learns the change by itself; the others need a new link: `sudo roommated user link NAME --server ADDRESS`. The Roommate app shows the same list, with a **Share** button for each user.

You can also edit `/etc/roommate/server.toml` yourself; see [Settings](configuration.md). Then check it and apply it:

```sh
sudo roommated restart
```

A restart disconnects clients for a moment; they reconnect on their own. If you edit the users file, the catalog or the certificates by hand, apply them with `sudo roommated reload`, which keeps everyone connected.

## 6. Check and troubleshoot

| Command | Shows |
|---|---|
| `sudo roommated --check` | Whether the configuration is valid. Errors name the setting, for example `websocket.domain`. |
| `sudo roommated status` | Whether the service runs and for how long, the ways in, and each user: enabled, connected now, and traffic this month. Traffic is kept in `/var/lib/roommated/usage.toml` across restarts; months are counted in UTC. |
| `sudo roommated selftest` | Checks the server from the machine itself: connects over the WebSocket and REALITY, whichever are on, and checks that something listens on the QUIC port. |
| `systemctl status roommated` | Whether the service runs. |
| `journalctl -u roommated -f` | The server log. |
| `roommated --reality-check HOST` | Whether a website is suitable to pretend to be. The last line says `suitable` or `usable only with care`. |

If another program has taken the port of WebSocket and the relay, and REALITY is on, the server starts with REALITY only: WebSocket, QUIC and the relay stay off until the port is free and you restart. The log names the port. The relay also stays off, and the rest works, when its certificate is missing or not from a public authority.

The self-test does not check the relay; use the `curl` line in [its section](#let-browsers-connect-without-the-app).

## Firewall

Roommate does not open ports in your firewall. Allow incoming TCP on the port clients use, and UDP on the same port while QUIC is on. `sudo roommated status` shows each way in with its port; it is 443 unless setup or you chose another.

## Settings and services

- [Settings](configuration.md): every setting in `/etc/roommate/server.toml`, and the catalog of services that go through the VPN.
- [Manage a server from programs](scripting.md): exit codes, JSON output, and an SSH key that runs only `roommated`.

## Update and uninstall

- Update: get the new source (`git pull --recurse-submodules`), build the packages again as in [step 1](#1-build-and-install), and install the new server package with `sudo apt install --reinstall ./roommate-server_*.deb`. The configuration is kept, and the service restarts.
- Uninstall: `sudo apt remove roommate-server` keeps the configuration; `sudo apt purge roommate-server` deletes it.
