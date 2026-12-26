# Architecture

This page explains how Roommate VPN works inside and where to find each part in the source. It is for people who want to read or change the code. To run a server, see [Server](server.md); for what is protected and what is not, see [Security](../SECURITY.md).

## The programs

| Program | What it is | Source |
|---|---|---|
| `roommated` | The server, and the commands that manage it. Linux. | `apps/roommated` |
| Roommate app | The client for macOS, iPhone and iPad. It can also manage servers over SSH. | `apps/Roommate Swift` |
| `roommate` | The client that the end-to-end tests run. | `apps/roommate` |

The client and server logic is in libraries under `src`. The programs read the configuration, supply the operating system's parts, and turn results into text.

```mermaid
flowchart TD
  app["Roommate app<br/>(Swift)"] --> apple["src/platform/apple<br/>C interface to the client"]
  app --> manager["src/manager<br/>servers over SSH"]
  cli["apps/roommate"] --> client
  cli --> platform["src/platform/linux, macos<br/>interfaces, routes, DNS"]
  apple --> client["src/client"]
  daemon["apps/roommated"] --> server["src/server"]
  daemon --> platform
  daemon --> admin["src/admin<br/>JSON of the commands"]
  manager --> admin
  client --> core["src/core"]
  server --> core
```

Dependencies go one way. `src/client` and `src/server` do not use each other; what both need is in `src/core`. Both reach the operating system only through interfaces that the programs implement: `Platform` in `src/client/platform.hpp`, and `ServerHooks` in `src/server/platform.hpp`.

## What happens when a client connects

The example uses REALITY and a server at `203.0.113.5`.

1. **The client opens a TCP connection** to `203.0.113.5:443` and starts TLS. Its first message is the one Chrome sends, with the name of the website the server stands in front of. One field that Chrome fills with random bytes holds an encrypted stamp instead.
2. **The server reads the first message.** If the stamp is valid, the server finishes TLS itself. If not, it connects to the website and passes the bytes both ways, so the visitor gets the real website. (`src/server/fronts/reality_front.cpp`)
3. **The user signs in.** Inside TLS the client opens an HTTP/2 stream and sends its token. The server answers with a random number, and the client proves that it has the user's secret. (`src/server/sessions/logins.cpp`)
4. **The server sets up the session.** It sends a session ID, the client's address, such as `10.66.0.2`, the DNS servers, the routes, the ways in that it has, and in listed mode the version of its catalog.
5. **The client configures the device:** it creates the tunnel interface and sets addresses, routes and DNS.

With WebSocket, steps 1 and 2 are an ordinary HTTPS connection and a WebSocket upgrade on the secret path. The rest is the same.

If the connection drops, the client connects again and names its session. For 2 minutes the server keeps the session, with its address, so connections inside the tunnel can go on.

## Ways in

Each way in is a listener in `src/server/fronts`, called a front. All of them hand their connections to the same sessions.

| Way in | Server | Client | Carries |
|---|---|---|---|
| REALITY | `reality_front.cpp` | `ws_client.cpp` | HTTP/2 inside TLS on TCP |
| WebSocket | `websocket_front.cpp` | `ws_client.cpp` | HTTP/2 inside a WebSocket on TCP |
| QUIC | `quic_front.cpp` | `quic_path.cpp` | HTTP/3 on UDP |

QUIC is not a way to sign in. After a client signs in over WebSocket, the server offers it a one-time token for QUIC. The client tries it while the tunnel already works, moves over when it gets through, and goes back when it fails. The rules for this are one small state machine that both sides use, `src/core/transport`.

An import link holds one way in. After each sign-in the server tells the client all the ways it has, and the client keeps that list for the next connection.

## Two ways to carry traffic

**Packets.** The client reads IP packets from the tunnel interface and sends them to the server, which writes them to its own tunnel interface. Linux then forwards them to the internet with the server's address. This carries everything: TCP, UDP and ping.

**Streams.** For TCP, sending packets inside another TCP connection is slow when the network loses data, because both layers send it again. So the client ends the app's TCP connection itself, with a small TCP stack ([lwIP](https://savannah.nongnu.org/projects/lwip/)), and sends only the bytes, each connection as its own stream. The server opens the connection to the website. The app hears "connected" only after the server has connected.

Streams are used for TCP whenever the server offers them, and packets for the rest. The client can be told to use only packets.

All streams share one connection, and an app may stop reading, for example when a video is paused. What waits for such an app must not fill the memory or hold up the others. So each stream may take at most half of what the others leave free, and its limit grows only while its app reads fast. An iPhone gives the VPN about 50 MB; `src/core/io/stream_window.hpp` keeps waiting downloads well below that.

| Part | Source |
|---|---|
| Messages, addresses and packets on the wire | `src/core/wire`, `src/core/tunnel` |
| HTTP/2 and HTTP/3 | `src/core/h2`, `src/core/quic` |
| What both offer for TCP streams (`StreamCarrier`) | `src/core/io/streams.hpp` |
| Padding that hides sizes (REALITY) | `src/core/tunnel/shaping.cpp` |
| Streams, client end | `src/client/streams` |
| Streams, server end | `src/server/stream_relay.cpp` |

## Listed mode

In `listed` mode only chosen services go through the VPN. The server has a catalog of services, each with domain names and address ranges. The client chooses from it, and the server keeps the choice with the session.

Address ranges become routes on the client. Domain names need one more step, because the addresses behind a name change. For example, `video.example` is listed:

1. An app asks for the address of `video.example`. The client handles DNS on the device, sees that the name is listed, and asks the server through the tunnel. Other names go to the device's usual DNS server.
2. The server looks the name up and gets `198.51.100.20`. It answers with a placeholder address from a reserved range, such as `198.18.0.5`, and remembers which real address it stands for.
3. The client has a route for the whole placeholder range, so the app's connection to `198.18.0.5` goes into the tunnel. The server puts the real address back.

This way only that name uses the tunnel, even if other websites share its address.

An app may remember a placeholder address longer than the server does, for example when the server restarted. The server refuses such a connection at once, so the app looks the name up again. A restarted server also starts at a random place in the range, so an old address does not lead to another site.

The server checks every packet and stream against the services the client chose, so a client that changes its routes gets nothing more.

| Part | Source |
|---|---|
| Catalog and choices | `src/server/policy/catalog_index.cpp`, `src/server/policy/routing.cpp` |
| DNS, client | `src/client/dns` |
| DNS and placeholder addresses, server | `src/server/dns` |
| Which destinations are allowed | `src/server/policy/access_rules.cpp`, `src/server/policy/destination.cpp` |
| Daily download of address ranges | `apps/roommated/commands/catalog_cli.cpp` |

## Inside the server

One thread runs an event loop ([libuv](https://libuv.org)) and owns all sessions, so session code needs no locks. `ServerCore` in `src/server/server_core.hpp` owns the parts, starts and stops them, and lets them find each other.

| Part | What it does | Source in `src/server` |
|---|---|---|
| `Sessions` | Opens, finds and closes sessions; counts what each user moved | `sessions/sessions.cpp` |
| `Logins` | Signs users in and answers their messages | `sessions/logins.cpp` |
| `TransportSwitch` | Decides which connection carries a session's traffic | `sessions/transport_switch.cpp` |
| `PacketPath` | Moves packets between sessions and the tunnel interface | `packet_path.cpp` |
| `StreamRelay` | Connects streams to websites | `stream_relay.cpp` |
| `Routing`, `AccessRules` | What clients send through the VPN; what they may reach | `policy` |
| `DnsProxy` | Answers DNS in listed mode | `dns` |

`roommated` is also the command that manages the server. A command such as `roommated user add` changes a file under a lock and then tells the running server through a local socket to read it again (`service/control.cpp`). Other clients stay connected. Changes to `server.toml` need a restart.

| Folder in `apps/roommated` | What it does |
|---|---|
| `config` | Reads and edits the files: `server.toml`, the users, the catalog and its downloaded ranges; the lock for edits |
| `service` | Parts of the running server: the local socket, the log, each user's traffic, who may sign in and where to |
| `machine` | Looks at the machine: ports in use, certificates, the website in nginx, Caddy or Let's Encrypt |
| `commands` | One file for each command. `setup.cpp` makes the files that are missing on a new server, and changes nothing else; `remote.cpp` is what an SSH key limited to `roommated` may run |

A folder uses only the ones above it. `main.cpp` starts the server or runs a command.

The network interface is created by the server itself. Firewall rules and address translation come from `packaging/lib/net-setup`, which systemd runs as root before the server starts.

## Inside the client

The client also runs on one thread. `ClientCore` in `src/client/client_core.hpp` connects, signs in, and connects again when the connection is lost. Where it is in this is one value, `Phase`. It owns these parts:

| Part | What it does | Source in `src/client` |
|---|---|---|
| `WsClient` | The connection the client signs in over | `connection/ws_client.cpp` |
| `TransportSwitch`, `QuicPath` | Which connection carries the traffic; the QUIC connection | `connection` |
| `Keepalive` | Notices that the server is silent | `connection/keepalive.cpp` |
| `StreamRouting`, `StreamStack` | TCP streams | `streams` |
| `DnsRelay` | DNS on the device | `dns` |
| `Device` | The tunnel interface and its network settings | `device.cpp` |

## Managing servers from the app

The app keeps no server state of its own. `src/manager` connects over SSH ([libssh2](https://libssh2.org)), runs `roommated … --json` and reads the answer. The types of these answers are in `src/admin/json.hpp`, which the server uses as well. Each server has its own thread, so a slow one does not hold up the others.

The Swift code sends requests to the manager and receives events, both as JSON (`src/manager/manager.h`). It holds the SSH key and draws the screens.

## The app's tunnel

On macOS and iOS the system runs the tunnel in a separate process, the packet tunnel extension (`RoommateTunnel`). It uses `src/client` through the C interface in `src/platform/apple/tunnel.h`. The app talks to the extension with short messages for status and choices.

## Tests

| Tests | What they cover | Run |
|---|---|---|
| `tests/unit` | One part at a time. The parts of `roommated` build only on Linux. | `ctest --test-dir build/debug -LE e2e` |
| `tests/e2e` | A real server and client in separate Linux network namespaces, with websites and DNS servers of their own. Needs root. | `sudo ctest --test-dir build/debug -L e2e` |
| `tests/fuzz` | The parsers that read messages from the network. | Build with the `fuzz` preset |

Build the tests with:

```sh
cmake --preset debug
cmake --build build/debug -j "$(getconf _NPROCESSORS_ONLN)"
```

The end-to-end tests show that things work. The unit tests show that wrong things are refused, so a unit test covers one of these:

- **What must fail:** bad input, a wrong key or certificate, a damaged message, a limit that is reached. One correct example stands next to the bad ones, because a check that refuses everything would pass as well.
- **What can be wrong without an error:** traffic counts, padding sizes, matching a name to a service.
- **What the end-to-end tests do not run:** the parts for Apple systems and most of the server manager.

A unit test is not needed when an end-to-end test would find the same mistake, or when it only checks the wording of a message.

`tests/data` holds the first messages of real Chrome connections. The client's own messages are compared with them.

## Libraries

They are Git submodules in `third_party`, built with the project; two have a small patch in `third_party/patches`.

| Library | Used for |
|---|---|
| BoringSSL (patched), brotli | TLS, and the certificates that Chrome accepts compressed |
| libuv | Event loop, sockets, timers |
| nghttp2; ngtcp2 and nghttp3 | HTTP/2; QUIC and HTTP/3 |
| uWebSockets | The WebSocket listener |
| lwIP (patched) | The client's end of TCP streams |
| libssh2 | Managing servers over SSH |
| toml++, glaze | TOML files; JSON |
| GoogleTest | Unit tests |
