# Roommate for Linux

An app for Linux desktops that connects the computer to a Roommate VPN server. It has two parts: a window that runs as you, and a small background service that runs the VPN. The VPN stays on when you close the window.

This app cannot manage servers. For that, use the `roommated` commands or [Roommate for macOS and iOS](../Roommate%20Swift/README.md).

**Not tested yet:** x86-64 packages, and everyday use on GNOME and KDE.

## What you need

- Debian 13, Ubuntu 26.04 or another system with Debian packages, systemd and Qt 6.8 or later. Ubuntu 24.04 has an older Qt.
- An import link or a configuration file from the server's operator. If you run the server, [add a user](../../docs/server.md#2-add-the-first-user) for this computer.

## Build and install

Install the build tools and Qt:

```sh
sudo apt install git cmake clang patch dpkg-dev \
  qt6-base-dev qt6-declarative-dev qt6-svg-dev
```

Get the source with its libraries:

```sh
git clone --recursive https://github.com/igorinvest/roommate roommate
cd roommate
```

Build the package and install it:

```sh
cmake --preset release -B build/app -DROOMMATE_BUILD_SERVER=OFF -DROOMMATE_BUILD_APP=ON
cmake --build build/app -j "$(getconf _NPROCESSORS_ONLN)"
(cd build/app && cpack)
sudo apt install ./build/app/roommate-app_*.deb
```

The background service starts at once, and each time the computer starts. It does not connect until you ask it to.

To install a newer build over the old one, add `--reinstall` to the last command: every package has the same version number.

## Connect

1. Open **Roommate** from the list of applications.
2. Paste the link and choose **Add**, or choose **Open File…**. You can also click the link: it opens the app.
3. Enter an administrator's password when the computer asks. The profile decides where the computer's traffic goes, so adding or removing one needs an administrator.
4. Turn the switch on.

In **Settings**:

| Tab | What you can change |
|---|---|
| **Connection** | The way in, QUIC, and streams or tunnel. If one way does not work on your network, try another. **Connect when the computer starts** is off until you turn it on. |
| **Traffic** | Send everything through the VPN, or only the services you choose |
| **Servers** | Add or remove a server. [Several servers](../../docs/several-servers.md) can be on at once |
| **Diagnostics** | What happened during the connection. **Copy Report** copies it, so that you can send it to the server's operator |

If your desktop shows icons in its panel, Roommate has one there: connect and disconnect from its menu. GNOME does not show such icons by default. Without one, closing the window also closes the app, and the VPN stays as it is.

## Who can use it

| Action | Who |
|---|---|
| Connect, disconnect, change settings | The person signed in at the computer |
| Add or remove a profile | An administrator, with their password |

Someone signed in from another machine, for example over SSH, can do neither unless they are root. The system's polkit decides; the rules are in `packaging/app/org.roommate.vpn.policy`.

The profile, with its secret, is in `/var/lib/roommate/`, which only root can read. The service never gives the secret back to the app.

## If something goes wrong

| What you see | What to do |
|---|---|
| The app says that the service is not running | `sudo systemctl restart roommate-app` |
| It does not connect | Read the message under the switch, then **Diagnostics** |
| You need more detail | `journalctl -u roommate-app` |

If the service is killed, it starts again and first undoes what it had changed in the network.

## Uninstall

```sh
sudo apt purge roommate-app
```

This disconnects and also deletes the profile. `sudo apt remove roommate-app` keeps the profile.

## Layout

| Path | What |
|---|---|
| `apps/Roommate Qt` | The window: C++ that talks to the service, and the screens in `qml/` |
| `apps/roommate-service` | The background service |
| `apps/common/tunnel_setup.cpp` | Checks of profiles and links, shared with the app for macOS and iOS |
| `packaging/app` | The systemd service, the polkit rules and the menu entry |

The window and the service exchange lines of JSON over `/run/roommate/service.sock`. `apps/roommate-service/protocol.hpp` lists the messages.
