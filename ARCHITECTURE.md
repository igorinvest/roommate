# Architecture

This page explains how Roommate VPN works inside. It follows one connection from the device to a website, and names no files: those are in the [source map](docs/source-map.md). To run a server, see [Server](docs/server.md); for what is protected and what is not, see [Security](SECURITY.md).

## The parts

The **client** runs on the user's device, inside the Roommate app. It takes the traffic that should go through the VPN and sends it, encrypted, to the server.

The **server** is a program called `roommated` on a Linux machine. It decrypts the traffic, sends it on to the internet from its own address, and returns the answers.

Both meet the operating system at a **tunnel interface**. This is a network interface like the one for Wi-Fi, but made by a program: what the system sends to it, the program receives.

## What happens when a client connects

In this example the server has the address `203.0.113.5` and stands in front of the website `www.example.com`.

1. **The client opens a connection** to `203.0.113.5`, as a browser opening `www.example.com` would. Its first message looks like Chrome's. One field that Chrome fills with random bytes holds an encrypted stamp instead.
2. **The server looks for the stamp.** If it is valid, the server answers the client itself. If not, it only passes the bytes between the visitor and the real website.
3. **The user signs in.** The client names its user, and the server answers with a random number. From that number and the user's secret the client makes a proof. The secret itself is not sent.
4. **The server opens a session.** A session is what the server remembers about a connected device: the user, the address it has inside the VPN, such as `10.66.0.2`, and the services it chose.
5. **The client sets up the device.** It creates the tunnel interface and tells the system which traffic to send there.

If the connection is lost, for example when a phone leaves Wi-Fi, the client connects again and names its session. The server keeps the session for 2 minutes, so the device gets the same address back.

## Ways in

The example used REALITY. There are four ways in, and a server can offer several. [Ways in, compared](WAYS-IN.md) sets them side by side.

| Way in | What it looks like from outside | How the server knows a client |
|---|---|---|
| REALITY | A visit to the website the server stands in front of | The stamp in the first message |
| WebSocket | An ordinary HTTPS connection | A secret path in the web address |
| QUIC | HTTP/3, the protocol browsers use over UDP | A one-time token |
| Relay | An ordinary HTTPS connection | A key with every request |

The first three are for the app. The relay is for browsers. A small extension tells the browser which sites to send there; the connection itself is the browser's own.

A way in does not carry traffic to the internet. It accepts one kind of connection and turns it into a form that the rest of the server understands. Everything after that is shared:

```mermaid
---
config:
  layout: dagre
  flowchart:
    rankSpacing: 26
    nodeSpacing: 30
---
flowchart TD
  client(["Client in the app"]) -->|"TCP, looks like a visit to a website"| reality["REALITY"]
  client -->|"TCP, an HTTPS connection; then UDP, if it gets through"| https
  browser(["Browser"]) -->|"TCP, an HTTPS connection"| relay["Relay"]
  subgraph https[" "]
    direction LR
    websocket["WebSocket"] <-->|"switch"| quic["QUIC"]
  end
  reality -->|"stamp is valid, user signs in"| session["Session<br/>the user, the address in the VPN, the chosen services"]
  https -->|"path is right, user signs in; for QUIC, token is valid"| session
  session -->|"IP packets: calls, ping, everything else"| packets["Packets<br/>the server's tunnel interface"]
  session -->|"bytes of TCP connections: most websites"| streams["Streams<br/>one connection to a website for each"]
  relay --->|"key is right: one stream for each request"| streams
  packets -->|"Linux sends them on"| internet(["Internet"])
  streams -->|"the server connects itself"| internet
  style https fill:transparent,stroke:#999,stroke-width:1px,stroke-dasharray:4 4
  classDef outside fill:transparent,stroke:#888
  class client,browser,internet outside
```

The rounded shapes are outside the server. Answers come back the same way.

**QUIC is only a faster path.** Nobody signs in over it. After a client signs in over WebSocket, the server gives it a token for QUIC. The client tries QUIC while the first connection already works, moves over if it gets through, and goes back if it stops working. The session stays the same. Clients on REALITY are not offered QUIC.

**The relay works without a session.** Say a browser uses it to open `video.example`:

1. The browser opens an HTTPS connection to the server and keeps it open.
2. For each connection to a website it sends one request, "connect me to `video.example`", with the user's key.
3. The server checks the key, looks up the name, and checks that the user may go to that address. Then it connects, and the request becomes a stream: from now on bytes pass both ways, without another check.

The browser's traffic never becomes packets, so it needs no address in the VPN. That is also why the relay carries websites but no calls.

The relay and WebSocket share one port. The first message of a connection says which version of HTTP the program speaks: browsers offer HTTP/2 and go to the relay, and the app's WebSocket offers only HTTP/1.1. A visitor without a key gets the same answer from both, "404 Not Found".

An import link holds one way in. After signing in, the client learns the others from the server and keeps them for the next connection.

## Two ways to carry traffic

**Packets.** Whatever an app sends arrives at the tunnel interface as packets. The client passes them to the server, the server puts them into its own tunnel interface, and Linux sends them to the internet. This works for everything: websites, calls, ping.

**Streams.** Most apps use TCP, which sends lost data again. The connection to the server is often TCP too. If one runs inside the other, both send the same lost data again, and everything slows down. So for TCP the client does not pass on packets. It takes the bytes out of the app's connection and sends only those, and the server opens a connection of its own to the website. Each app connection becomes one stream.

Many streams share one connection to the server. When an app stops reading, for example because a video is paused, its data has to wait. Each stream may hold only a limited amount, so a paused video neither fills the memory nor holds up the other apps.

A stream ends when the connection that carries it is lost, and the app opens a new one. Packets just continue on the next connection.

## Sending only some services

A server can send all traffic or only some of it. In `listed` mode only chosen services go through the VPN, and everything else goes directly. The server has a list of services, the catalog, with the domain names and addresses of each. The client chooses from it.

A name needs an extra step, because the addresses behind it change and other websites may share them. Say `video.example` is chosen:

1. An app asks for the address of `video.example`. The client sees that the name is chosen and asks the server. For other names it asks the device's usual DNS server.
2. The server finds the real address, `198.51.100.20`. It does not send that one, but a placeholder, `198.18.0.5`, and remembers what it stands for.
3. The app connects to `198.18.0.5`. All placeholders go through the tunnel, so this connection does too, and the server puts the real address back.

So only `video.example` uses the tunnel, even if another website has the same address.

The server checks all traffic against the services the client chose. A client that changes its own settings gets nothing more.

The relay needs no placeholders, because the browser sends the name itself. A browser cannot choose services, so it gets the ones that are on by default in the catalog.

An app may still use a placeholder that the server forgot in a restart. The server refuses that connection at once, and the app asks for the name again.

## Many clients at once

The server does all of this in one thread. It does not wait for any one client: when something arrives, on whichever connection, it handles that and goes on to the next. So no two pieces of code change a session at the same time. The client works the same way.

## Changing a running server

Commands such as `roommated user add` change a file and then tell the running server to read it again. Everyone stays connected. Changes to the main settings need a restart, and clients then connect again on their own.

The app manages a server with the same commands. It connects over SSH, runs them, and shows the answers. It keeps no copy of the server's state, so it always shows what the server says.

## The app on Apple devices

On macOS and iOS the system runs the tunnel in a process of its own, apart from the app. That process holds the client. So the VPN stays on when the app is closed, and the app only asks it for its state and passes on what the user chooses.

## The app on Android

On Android the client runs in a service inside the app. The system keeps that service running when the screens are closed, and can start it without them for an always-on VPN. The service leaves the app itself out of the VPN, so that the connection to the server does not go into its own tunnel. While the client starts again with other settings, the service holds on to the network interface, so nothing goes around the VPN in between.

## The app on Linux and Windows

The app on Linux and Windows is divided the same way. A background service holds the client and runs with the rights to change the network. The window runs as the user, without special rights, and exchanges short messages with the service. For each request the service asks the system whether that user may do it: the person at the computer may connect and disconnect, and adding a profile needs an administrator.

Windows needs more than Linux to keep DNS inside the VPN. It may ask the DNS servers of several networks at once and take the first answer, so a system rule sends every lookup to Roommate. When all traffic goes through the VPN, lookups that go around it are also blocked.
