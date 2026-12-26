# Settings

This page lists the settings of a Roommate server and explains its catalog of services. To set up a server, see [Server](server.md).

The settings are in `/etc/roommate/server.toml`. It has one section for each part of the server. Each way clients connect has its own section, which is used only with `enabled = true`:

```toml
[tunnel]
pool = "10.66.0.0/24"
dns = ["1.1.1.1"]

[reality]
enabled = true
listen = "0.0.0.0:443"
target = "www.example.com:443"
server_names = ["www.example.com"]
private_key = "..."
short_ids = ["a1b2c3d4"]

[websocket]
enabled = false
listen = "unix:/run/roommated/ws.sock"
path = "/3f9a1c7e2b5d8a04"

[quic]
enabled = false

[relay]
enabled = false

[routing]
mode = "listed"

[log]
level = "info"
```

A section that is off may hold unfinished values; they are checked only when it is turned on. At least one of `[reality]` and `[websocket]` must be on. `roommated config keys` lists every setting, including the few not described here.

## `[tunnel]`

| Key | Meaning | Default |
|---|---|---|
| `pool` | Private address range for clients. One address per connected client. | required |
| `interface` | Name of the tunnel network interface. | `roommated0` |
| `dns` | DNS servers that clients use through the tunnel. | none |
| `mtu` | Packet size inside the tunnel. | `1280` |
| `max_devices` | How many devices one user may have connected at once, so that one user cannot take every address in `pool`. One more is refused; the others stay connected. | `10` |
| `blocked_ports` | Destination TCP and UDP ports clients may not connect to through the VPN. 25 is mail delivery, which spam uses; mail apps use other ports. `[]` for none. | `[25]` |
| `only_allowed_ports` | Close every port that is not in `allowed_ports`. Name lookups at the `dns` servers and ping always work; other traffic without ports is dropped. | `false` |
| `allowed_ports` | The ports and ranges for `only_allowed_ports`. `blocked_ports` wins over it. | `["80", "443", "465", "587", "993", "995", "3478-3481", "5223", "5228-5230", "19302-19309"]`: websites, mail apps, calls and notifications |

## `[reality]`: pretend to be another website (REALITY)

| Key | Meaning | Default |
|---|---|---|
| `enabled` | Use this way. | `true` if the section exists |
| `listen` | Address and port to accept clients on. | `0.0.0.0:443` |
| `target` | The website to pretend to be, as `host:port`. With the VPN in front of your own website, its local address, such as `127.0.0.1:8443`. | required |
| `server_names` | Site names clients may use. The first one goes into client configurations. Needed when `target` is an address. | the name in `target` |
| `private_key` | The server's key. Make a new one with `roommated --reality-keygen`. | required |
| `short_ids` | Up to 16 hexadecimal digits each, an even number of them, for example `a1b2c3d4`. | required |
| `shaping` | `reality` pads traffic to hide its shape (costs up to 30% extra bandwidth); `off` turns it off. | `reality` |
| `congestion` | How the server's connections react to lost packets: `bbr` keeps speed up on long or lossy paths; `cubic` is the Linux default; `system` uses the machine's setting. | `bbr` |
| `max_time_diff_s` | How far a client's clock may differ, in seconds. | `120` |

## `[websocket]`: WebSocket, without REALITY

| Key | Meaning | Default |
|---|---|---|
| `enabled` | Use this way. | `true` if the section exists |
| `certificate` | `web-server`, `roommate` or `files`; see [Choose how clients connect](server.md#3-choose-how-clients-connect-optional). QUIC uses the same certificate. | `web-server` |
| `address` | Without a web server in front: address and TCP port for clients. REALITY cannot use the same port. | `0.0.0.0:443` |
| `listen` | With `web-server`: `unix:/path` or `address:port` that your web server forwards to. | `127.0.0.1:8080` |
| `path` | The tunnel path. Everything else gets "404 Not Found". | `/tunnel` |
| `domain` | The server's domain. It goes into client configurations and is used by the self-test. Without a web server in front it may be empty; links then use the server's address. | none |
| `cert`, `key` | With `files`: certificate (full chain) and key files, PEM, that the `roommated` account can read. Empty: the certificate sent with `config import-certificate`. With `web-server`: the same for QUIC, if Roommate cannot find the website's certificate itself. After replacing one that is not publicly trusted, restart the server and send new links, unless the new one has the same key. | none |
| `congestion` | As in `[reality]`. Behind a web server, that server owns the connection to the client and the system setting applies: put `net.ipv4.tcp_congestion_control = bbr` in a file in `/etc/sysctl.d`. | `bbr` |

## `[quic]`: QUIC on UDP

| Key | Meaning | Default |
|---|---|---|
| `enabled` | Use QUIC. Needs `[websocket]` on: WebSocket clients move to it. | `true` if the section exists |
| `listen` | Address and UDP port. | required |
| `public_port` | The UDP port clients use, if a firewall or NAT maps it to a different one. | the `listen` port |
| `retry_min_s` | How long a client waits before trying QUIC again after it failed, in seconds. | `30` |

## `[relay]`: a proxy for browsers

| Key | Meaning | Default |
|---|---|---|
| `enabled` | Let browsers use the server as an encrypted proxy, without the app. | `false` |

The relay has no port, domain or certificate of its own. It uses `address`, `domain` and the certificate from `[websocket]`, also when `[websocket]` is off. It needs a domain, a certificate from a public authority, and a DNS server in `tunnel.dns` or `routing.resolver`. How to turn it on: [The relay](server.md#let-browsers-connect-without-the-app).

## `[routing]`, `[server]`, `[log]`

| Key | Meaning | Default |
|---|---|---|
| `routing.mode` | `listed` (only the services in the catalog) or `full` (all traffic). | `listed` |
| `routing.catalog` | Catalog file. | `/etc/roommate/catalog.toml` |
| `routing.ranges` | Where downloaded ranges and community lists are saved. | `/var/lib/roommated/ranges.toml` |
| `routing.resolver` | DNS server the server uses to look up listed names. | the first of `tunnel.dns` |
| `server.users` | Users file. | `/etc/roommate/users.toml` |
| `server.certificate` | Where Roommate keeps the certificate it makes, with its key. | `/var/lib/roommated/certificate.pem` |
| `server.control` | Local socket that commands use to apply their changes at once; empty turns it off. | `/run/roommated/control.sock` |
| `server.usage` | Where the server keeps each user's traffic, this month and in all; empty turns it off. | `/var/lib/roommated/usage.toml` |
| `log.level` | `debug`, `info`, `warn` or `error`. | `info` |
| `log.format` | `text` for people; `kv` for scripts (`event=NAME key=value ...`). | `text` |
| `log.stats_interval_s` | How often the server logs its counters, in seconds; `0` turns it off. | `300` |

## Services

In `listed` mode, clients send only the services in the **catalog** through the VPN. Everything else goes directly, as without a VPN. The catalog is `/etc/roommate/catalog.toml`.

A new server's catalog has two example sites, unless whoever built it [chose another list or none](release.md#1-choose-the-services). Add your own in the app (**Services**, then **Add Site or App**) or with [`roommated catalog add`](#add-a-service); edit the file to change services. [Remove one](#remove-a-service) in the app or with a command. Services are on for every client, except those marked `default = false`, which a client uses only if it chooses them. Package upgrades keep your changes. With no services in it, nothing goes through the VPN, and `roommated status` warns about it.

To send all traffic through the VPN instead, set:

```toml
[routing]
mode = "full"
```

### Add a service

```sh
sudo roommated catalog add "Chat app" chat.example cdn.chat.example AS64500 203.0.113.0/24
```

The first word is the name; the rest are the sites, IPv4 addresses or ranges, and network numbers it uses. A link such as `https://www.chat.example/login` counts as its site, without `www.`. The service goes to the end of the catalog, and connected clients get it at once. Clients get the whole catalog in one message of at most 1 MB, which is tens of thousands of sites; `catalog add` refuses a service that would make it longer. A list too long for a command line goes to standard input, with `-` in place of the sites. After adding a network number, [download its ranges](#automatic-updates).

In the app you can also search for a service by name or site, and it fills in the sites. The search uses the lists of [domain-list-community](https://github.com/v2fly/domain-list-community): the app downloads all of them from GitHub at the first search and looks through them on your device. Check the sites before you add them.

With **Keep up to date from the community list** on, the server follows that list and [updates the sites once a day](#automatic-updates). Turn it off to change the sites yourself; the service then keeps the sites you give it. On the command line, name the list:

```sh
sudo roommated catalog add Spotify spotify.com --list spotify
```

### Remove a service

In the app, open the service and choose **Delete**. On the server, use its `id`, which `roommated catalog list` prints first:

```sh
sudo roommated catalog remove chat-app
```

Connected clients stop using it at once. The rest of the file stays as it is, with your comments. The app does not edit a service: copy its sites, delete it and add it again.

### Catalog format

```toml
version = "1"

[[service]]
id = "video"
name = "Video site"
domains = ["video.example", "cdn.video.example"]

[[service]]
id = "chat"
name = "Chat app"
domains = ["chat.example"]
asn = [64500]
ranges_url = "https://chat.example/ranges.txt"
prefixes = ["203.0.113.0/24"]
default = false
```

| Key | Meaning |
|---|---|
| `id` | Short name that clients use to pick the service. |
| `name` | Name shown to users. |
| `domains` | Domain names. Subdomains are included. The server looks them up when a client asks, so address changes need no edits. |
| `asn` | Network numbers. Their address ranges are downloaded from the RIPE registry. |
| `ranges_url` | An address list published by the service itself (an `https://` link). |
| `list` | A list of [domain-list-community](https://github.com/v2fly/domain-list-community), such as `spotify`. Once downloaded, its sites replace `domains`. |
| `prefixes` | Address ranges you add by hand. Always applied. |
| `default` | `false`: listed, but clients use it only if they name it. Default `true`. |

Domain names cover websites. Some apps also connect to addresses directly, for example for calls; for those, add `asn`, `ranges_url` or `prefixes`. Ranges wider than `/16` are skipped.

After editing the catalog, apply it without disconnecting anyone:

```sh
sudo roommated reload
```

### Automatic updates

Once a day, `roommated catalog refresh` downloads the ranges for every service with `asn` or `ranges_url`, and the sites for every service with `list`, saves them to `/var/lib/roommated/ranges.toml`, and applies them. It also runs once right after installation. Run it yourself after adding a source:

```sh
sudo -u roommated roommated catalog refresh
```

If a download fails, the last good ranges and sites are kept. If a service's ranges change by more than half, or more than half of its sites are gone from the list, the change is held back and the old ones stay. To accept such a change, run `roommated catalog refresh --accept`. New ranges and sites that would make the catalog longer than 1 MB are never taken. Check the last run with `journalctl -u roommated-catalog`. `roommated catalog list` shows each service with its domains, prefixes and downloaded ranges.

If a source stops working, add the ranges you need to `prefixes`: they apply whatever happens to the downloads.
