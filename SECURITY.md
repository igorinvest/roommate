# Security

This page says what Roommate VPN protects, how, and what it does not protect.

**Status: experimental.** Nobody outside the project has audited it. Do not rely on it where a failure would put someone at risk.

## Report a problem

Report security problems in private: on GitHub, open the repository's **Security** tab and choose [**Report a vulnerability**](https://github.com/igorinvest/roommate/security/advisories/new). You need a GitHub account. Please do not open a public issue for them.

Say what happens, how to repeat it, and which commit you built from. Leave out import links, private keys and addresses of real servers, here and in public issues.

## Who can see what

| Who | Can see | Cannot see |
|---|---|---|
| Someone on the client's network, or anywhere up to the server | The server's address, the site name in the connection's first message, and the times and amounts of traffic. In `listed` mode also everything that does not go through the VPN. | What goes through the tunnel, and the sites it goes to. |
| Someone who connects to the server without a key | With REALITY, the website it stands in front of. With WebSocket, your website or "404 Not Found". | That a VPN runs there, as far as we know. See [Limits](#limits). |
| The server's operator, or anyone who takes over the server | The sites and addresses each user reaches through the VPN, and any traffic that the sites do not encrypt themselves. | The content of HTTPS connections, and traffic that does not go through the VPN. |
| The websites | The server's address in place of the client's, for traffic through the VPN. | The client's address, unless the website learns it another way. |

**The client trusts its server completely.** The server gives the client its address, DNS servers and routes, so it decides which traffic it receives. Import links only from an operator you trust.

## How a connection is protected

**Encryption.** All traffic runs inside TLS or QUIC, from [BoringSSL](https://boringssl.googlesource.com/boringssl/). Roommate adds no encryption of its own for the traffic. REALITY and QUIC use TLS 1.3 only; WebSocket accepts TLS 1.2 or 1.3. A recorded connection cannot be decrypted later with the server's REALITY key.

**The client checks the server.**

- *REALITY:* the server proves that it holds the private key that belongs to the public key in the user's link. The proof is in the certificate it sends.
- *WebSocket and QUIC:* the certificate must come from a public authority and match the domain. When it does not, the link carries the certificate's fingerprint and the client accepts only that one.

**The server checks the client, in up to two steps.**

1. *REALITY only:* the client's first message carries an encrypted stamp with the time and an ID. Making one takes the server's public key and the ID, which are in every link. The server accepts each stamp once, and only within 2 minutes of its own time. Every other connection is passed on to the website.
2. *Always:* the user signs in inside the encrypted connection. The server sends a random number, and the client answers with an HMAC-SHA-256 of it made with the user's secret. The secret itself is never sent.

*The relay* works differently, because browsers can only send a password. The server makes a key for each user from the user's secret and a key of its own, and the browser sends it with every request, inside TLS. The server checks it each time. The user's secret is not sent and cannot be worked out from the key. Someone without a key gets the answers of an ordinary web server.

Moving a session to QUIC takes a token that the server makes for that session. It works once and expires after 60 seconds. The client also proves again that it has the user's secret.

**Clients reach only the internet.** The server refuses connections from clients to itself, to other clients, and to private, loopback, link-local, multicast and reserved addresses. It also refuses port 25 by default. The rules are applied both in the server's firewall and in the program. In `listed` mode the server also refuses every destination that is not in the services the client chose.

**Disabling or removing a user** ends their sessions at once.

## Secrets, and what happens if one leaks

| Secret | Where it is | If someone gets it |
|---|---|---|
| A user's link or configuration | The user's device; on the server in `users.toml` | They can use the VPN as that user. Remove the user and add them again. |
| A user's relay password | The browser; the server makes it from `users.toml` and `relay.key` | They can use the relay as that user, but not sign in to the VPN. Remove the user and add them again. |
| `relay.key` | `/var/lib/roommated/` | They can find out that the server has a relay, but cannot use it without a user's secret. Delete the file and restart; every relay password then changes. |
| REALITY's `private_key` | `server.toml` | They can pose as your server and recognise its clients' first messages. Make a new key with `roommated --reality-keygen`; everyone needs a new link. |
| `reality.short_ids`, `websocket.path` | `server.toml` and every link | They can find out that the server runs Roommate, but cannot sign in. Change them; everyone needs a new link. |
| Certificate keys | `/var/lib/roommated/` | They can pose as your server to WebSocket and QUIC clients. Replace the certificate; send new links if yours carry its fingerprint. |
| The app's SSH key | The Secure Enclave of the device, or its Keychain | They can manage the server. Remove the key under **Access** in the app, or from `~/.ssh/authorized_keys`. |

All users of a server share the REALITY public key, the short ID and the hidden path. A removed user can no longer sign in, but can still tell that the server runs Roommate. Change those values if that matters.

An import link is only encoded, not encrypted. Treat it like a password.

## What is stored and logged

- **Server log:** the names of users with the times their sessions start and end, and amounts of traffic. It does not contain the sites or addresses users reach, or the addresses they connect from.
- **`usage.toml`:** traffic per user, for this month and in all. Set `server.usage` to empty to turn it off.
- **DNS:** lookups that belong to the VPN go through the tunnel, so the client's network does not see them. The server then asks the DNS server in `tunnel.dns`, or `routing.resolver`, over ordinary unencrypted DNS. That DNS server, and the network your server is in, see the names, but only your server as the one who asks.
- **Requests the server makes itself:** the RIPE registry, the `ranges_url` addresses in the catalog and, if a service follows a community list, the file with all those lists on GitHub once a day, and the REALITY website every few minutes.
- **The client** keeps its configuration in a file that only its owner can read; it refuses one that others can read. The app for macOS and iOS keeps it in the system's VPN settings. The app for Linux keeps it in `/var/lib/roommate/`, which only root can read. The app for Windows keeps it beside the program, in a folder that only administrators and the system can read. The app for Android keeps it in its own private storage, which other apps cannot read, and leaves it out of backups.

Roommate sends no usage or crash reports to anyone.

## How the server is confined

The service runs as its own user, `roommated`, not as root. It keeps two privileges: managing the network and listening on ports below 1024. systemd gives it a read-only file system apart from its own folders, no access to home folders, and only the `/dev/net/tun` device. Short helper steps run as root before and after it, to set up the firewall rules and to read the website's certificate.

`roommated setup` and the package never change a web server or a configuration file that already exists.

A program or the app can manage the server with an SSH key that runs only `roommated` commands and cannot change settings that name files. Such a key can still add users and change how the server is reached, so protect it like an administrator's password. See [Manage a server from programs](docs/scripting.md#a-key-that-runs-only-roommated). The app remembers the server's SSH host key when you add the server and refuses any other.

## Limits

- **It does not make you anonymous.** The operator sees where your traffic goes, and websites can still recognise you by your accounts and browser.
- **There is no kill switch.** While the client reconnects, its routes stay, and traffic for the tunnel waits. When the client is stopped or crashes, traffic goes directly again.
- **The tunnel carries only IPv4.** In `full` mode the client blocks IPv6 beyond the local network, so that it cannot go around the tunnel; apps then use IPv4. In `listed` mode IPv6 is left alone, but listed sites get only IPv4 addresses.
- **The browser extension keeps its link unencrypted** in the browser's profile. Private windows go directly until the user allows the extension there.
- **The relay covers one program.** Only websites that the browser opens through it go to the server; calls, and everything else on the device, go directly.
- **Local networks stay reachable** outside the tunnel, also in `full` mode.
- **Hiding is best effort.** Someone who studies the traffic may still tell that it is a VPN.
- **A web server in front sees what is inside its TLS connection**, including sign-ins and tunnel traffic, because it decrypts it. Run it on the same machine.
- **It does not protect against floods.** The server limits how many connections a signed-in user opens through it, not how many arrive from outside.
  - *A web server in front* (WebSocket on your own website) takes those connections first, so its limits apply, such as `limit_conn` and `limit_req` in nginx. With REALITY, Roommate is in front, and the web server's limits do not protect it.
  - *fail2ban* cannot help with Roommate, because it needs client addresses in a log and Roommate does not log them. It is still useful for SSH.
  - *Your hosting provider* has to stop a flood that fills the server's network connection. Nothing on the server can.

## How it is tested

Unit tests run with AddressSanitizer and UndefinedBehaviorSanitizer. End-to-end tests run a real server and client in separate Linux networks; they check, among other things, wrong keys, replayed connections, forged routes, removed users and leaks around the tunnel. The parsers for messages from the network have fuzz targets in `tests/fuzz`.
