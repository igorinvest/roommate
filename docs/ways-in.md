# Ways in, compared

A way in is how a device reaches the server. There are four, and a server can offer several at once. This page compares them. How they work together is in [Architecture](architecture.md#ways-in); how to turn them on is in [Server](server.md#3-choose-how-clients-connect-optional).

REALITY, WebSocket and QUIC are for the Roommate app. The relay is for browsers and other programs that can use an encrypted proxy with a password. A **proxy** is a server that a program asks to connect to a website for it.

A **stream** is one connection to a website, carried inside the connection to the server.

## Which one to use

| | REALITY | WebSocket | QUIC | Relay |
|---|---|---|---|---|
| **Best for** | A server without a domain, or in front of a website | A server on its own, or behind your own website | Speed on networks that lose data | Websites in one browser, without the app |
| **Main weakness** | Needs a suitable website to stand in front of | Visitors see your own domain or address | Some networks do not let UDP through | No calls |

## What the user needs

| | REALITY | WebSocket | QUIC | Relay |
|---|---|---|---|---|
| **Program** | The Roommate app | The Roommate app | The Roommate app | Chrome with the [Roommate extension](../apps/Roommate%20Browser/README.md), or a program that supports an HTTPS proxy with a password |
| **Can be the first connection** | Yes | Yes | No, only after signing in over WebSocket | Yes |
| **Carries** | Everything | Everything | Everything | TCP only: websites, but no calls or ping |
| **Covers** | The whole device, or chosen services | The same | The same | Only the program that uses it |

## What the server needs

| | REALITY | WebSocket | QUIC | Relay |
|---|---|---|---|---|
| **Port** | TCP | TCP; its own port, or none behind a web server | UDP | TCP, the same port as WebSocket |
| **Domain** | No | No; yes behind a web server | As WebSocket | **Yes** |
| **Certificate** | None of its own | Roommate's own, yours, or the web server's | The same one as WebSocket | The same one, and it must be **from a public authority** |
| **Website** | Yes, yours or another one | Optional | No | No |

## What others see

| | REALITY | WebSocket | QUIC | Relay |
|---|---|---|---|---|
| **On the network** | A visit to the website in front | An HTTPS connection to your domain or address | HTTP/3 to your domain or address | An HTTPS connection to your domain |
| **A stranger who connects** | That website | Your website, or "404 Not Found" | No website | "404 Not Found" |
| **The first message** | Matches Chrome's | Matches Chrome's | Roommate's own | The browser's or program's own |

Hiding is best effort for all of them; see [Security](../SECURITY.md#limits).

## How it works inside

| | REALITY | WebSocket | QUIC | Relay |
|---|---|---|---|---|
| **Inside the connection** | HTTP/2 in TLS | HTTP/2 in a WebSocket | HTTP/3 | HTTP/2 in TLS |
| **Lets a client in by** | A stamp in the first message | A secret path | A token that works once, for 60 seconds | A key |
| **The user is checked** | Once per connection | Once per connection | Once per connection | Once per stream |
| **What is sent to sign in** | A proof made with the secret | The same | The same | A key made from the secret. The secret stays on the server |
| **Session** | One per device | One per device | The one from WebSocket | None; the server only counts the user's traffic and streams |
| **Address in the VPN** | Yes | Yes | Yes | No |
| **Moves traffic as** | Packets and streams | Packets and streams | Packets and streams | Streams |
| **Names in `listed` mode** | Placeholder addresses | Placeholder addresses | Placeholder addresses | The name is in the request |
| **When the connection is lost** | The session is kept for 2 minutes; streams end | The same | Traffic goes back to WebSocket; streams end | Streams end; the program connects again |
| **Moves to QUIC by itself** | No | Yes | – | No |
