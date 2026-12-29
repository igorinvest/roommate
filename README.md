# Roommate VPN

Roommate VPN is a VPN that you run on your own server. Your connection looks like an ordinary HTTPS visit to a website.

**Status: experimental.** It has not been audited, and the protocol may change at any time: run a server and clients built from the same source. Read [Security](SECURITY.md) before you rely on it.

## Features

- Stands in front of a real website, yours or another one. Anyone who connects without a key gets that website. This is the REALITY protocol.
- Or works as an ordinary HTTPS server: on its own, or on a secret path of your website. It can also use QUIC.
- Can also serve browsers without the app, through an extension for Chrome. This uses the relay, which is off until you turn it on.
- Over TCP, the client's first TLS message matches the Chrome browser.
- Sends only the services you list through the VPN, or everything.
- Reconnects on its own after network changes.
- Server: Linux. Client: an app for macOS, iPhone and iPad, and one for Linux desktops. The apps for Android and Windows have not been tested on real devices yet.

The repository contains source code only. You build the server and the app yourself.

## Set up a server

> [!IMPORTANT]
> On a new server, `tools/install-server.sh` asks a few questions, installs everything and prints the first user's link. You can also install the server package yourself. Then add users and change settings, in one of two ways:
>
> 1. **On the server**, with `roommated` commands.
> 2. **From the Roommate app** for macOS and iOS: **Servers → Add Server**. The app connects to the server over SSH.
>
> See [Server: install and configure](docs/server.md).

## Use the app

The Roommate app for macOS, iPhone and iPad connects to the VPN and can also manage your servers.

- **Connect:** paste the import link from the server's operator, or open the configuration file, then turn the VPN on. On a Mac you can also do this from the menu bar.
- **Choose what goes through the VPN:** everything, or only the services you pick from the server's list.
- **Choose how to connect:** any of the ways the server offers.
- **Manage servers:** add users and share their links, change settings, and run the self-test, over SSH.

> [!IMPORTANT]
> You build the app yourself in Xcode, and it needs a **paid Apple Developer account**, even to try it on your own device. With a free account it builds, but the system does not start the VPN.

See [Roommate for macOS and iOS](apps/Roommate%20Swift/README.md).

**On Linux**, the app connects, chooses services and chooses how to connect, but does not manage servers. It needs no account. See [Roommate for Linux](apps/Roommate%20Qt/README.md).

**On Android**, the app connects, chooses services or apps, and chooses how to connect, but does not manage servers. It has been tried only on emulators. See [Roommate for Android](apps/Roommate%20Android/README.md).

**On Windows**, there is the same app, not yet tested on a real Windows computer. See [Roommate for Windows](apps/Roommate%20Qt/Windows.md).

## Documentation

| To | Read |
|---|---|
| Set up and run a server | [Server](docs/server.md) |
| Look up a setting, or choose which services go through the VPN | [Settings](docs/configuration.md) |
| Use several servers in one app | [Several servers](docs/several-servers.md) |
| Compare the ways to connect | [Ways in, compared](WAYS-IN.md) |
| Build the app for macOS, iPhone and iPad | [Roommate for macOS and iOS](apps/Roommate%20Swift/README.md) |
| Build the app for Android | [Roommate for Android](apps/Roommate%20Android/README.md) |
| Build the app for Linux | [Roommate for Linux](apps/Roommate%20Qt/README.md) |
| Build the app for Windows | [Roommate for Windows](apps/Roommate%20Qt/Windows.md) |
| Open websites through the server in Chrome, without the app | [Roommate for Chrome](apps/Roommate%20Browser/README.md) |
| Build packages on one machine and install them on another | [Build packages](docs/packages.md) |
| Release the app and server under your own name | [Release under your own name](docs/release.md) |
| Manage a server from scripts | [Manage a server from programs](docs/scripting.md) |
| Know what is protected and what is not | [Security](SECURITY.md) |
| Understand or change the code | [Architecture](ARCHITECTURE.md), [Source map](docs/source-map.md), [Tests](docs/testing.md) |

## Licence

[Apache-2.0](LICENSE)
