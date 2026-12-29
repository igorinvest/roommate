# Source map

This page says which folder to open for what. How the parts work together is in [Architecture](../ARCHITECTURE.md); read that first.

## Programs

| Folder | What it is |
|---|---|
| `apps/roommated` | The server, and the commands that manage it |
| `apps/Roommate Swift` | The app for macOS, iPhone and iPad |
| `apps/Roommate Android` | The app for Android |
| `apps/Roommate Qt` | The app for Linux and Windows: the window |
| `apps/roommate-service` | The app for Linux and Windows: the background service, which runs the tunnel |
| `apps/Roommate Browser` | The browser extension: a common part, and a folder for each browser |
| `apps/roommate` | The client that the end-to-end tests run |
| `apps/common` | Small parts that several programs use, such as the checks of profiles and links |

The programs are small. Most of the work is done by the libraries below.

## Libraries

```mermaid
flowchart TD
  app["The app"] -->|"runs the tunnel"| client["src/client"]
  app -->|"manages servers over SSH"| manager["src/manager"]
  daemon["roommated"] -->|"runs the server"| server["src/server"]
  client -->|"shared code"| core["src/core"]
  server -->|"shared code"| core
```

| Folder | What is in it |
|---|---|
| `src/server` | Ways in (`fronts`), signing in and sessions (`sessions`), what clients may reach (`policy`), names in listed mode (`dns`) |
| `src/client` | Connecting (`connection`), TCP streams (`streams`), names on the device (`dns`), using several servers at once (`servers`) |
| `src/core` | What both sides need: messages, encryption, HTTP/2, QUIC |
| `src/manager` | Managing servers from the app |
| `src/admin` | The answers of `roommated … --json`, for the server and the manager |
| `src/platform` | What differs between Linux, Windows, Android, macOS and iOS: interfaces, routes, DNS |

The client and the server do not use each other's code.

## Inside `apps/roommated`

| Folder | What it does |
|---|---|
| `config` | Reads and edits the configuration files |
| `service` | Parts of the running server, such as its log and traffic counts |
| `machine` | Looks at the machine: ports, certificates, the web server |
| `commands` | One file for each command |

Each folder uses only the ones above it.

## Everything else

| Folder | What is in it |
|---|---|
| `config` | The files a new server starts with |
| `packaging` | Linux packages, the Windows installer, systemd services, firewall rules |
| `tests` | See [Tests](testing.md) |
| `third_party` | Libraries by others, as Git submodules; two have a small patch |
