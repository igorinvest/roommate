# Roommate for Windows

An app for Windows 10 (version 1809 or later) and Windows 11 that connects the computer to a Roommate VPN server. It has two parts: a window that runs as you, and a small background service that runs the VPN. The VPN stays on when you close the window.

This app cannot manage servers. For that, use the `roommated` commands or [Roommate for macOS and iOS](../Roommate%20Swift/README.md).

> [!IMPORTANT]
> **Not tested on a real Windows computer yet.** The window, the service, import links and the connection to a server work under Wine. Wine has no VPN interfaces, so nobody has seen this app carry traffic. Do not rely on it yet.

## What you need

- A computer with Debian 13 to build the installer. On Windows, [Debian in WSL](https://learn.microsoft.com/windows/wsl/install) should do as well. The version matters: Debian's Qt tools have to match the Qt for Windows below.
- An import link or a configuration file from the server's operator. If you run the server, [add a user](../../docs/server.md#2-add-the-first-user) for this computer.

## Build the installer

Install the build tools:

```sh
sudo apt install git curl xz-utils cmake ninja-build clang patch nasm nsis pipx \
  qt6-base-dev qt6-declarative-dev qt6-svg-dev
```

Get the source with its libraries:

```sh
git clone --recursive https://github.com/igorinvest/roommate roommate
cd roommate
```

Get the compiler for Windows, [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), and Qt for Windows:

```sh
mkdir -p build/tools/llvm-mingw
curl -L "https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-$(uname -m).tar.xz" \
  | tar xJ -C build/tools/llvm-mingw --strip-components=1
pipx run --spec aqtinstall aqt install-qt windows desktop 6.8.2 win64_llvm_mingw -O build/tools/qt
```

Build:

```sh
cmake -G Ninja -B build/windows -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/toolchain-windows-amd64.cmake" \
  -DROOMMATE_MINGW="$PWD/build/tools/llvm-mingw" \
  -DROOMMATE_QT="$PWD/build/tools/qt/6.8.2/llvm-mingw_64" \
  -DQT_HOST_PATH=/usr -DQT_HOST_PATH_CMAKE_DIR="/usr/lib/$(gcc -print-multiarch)/cmake" \
  -DROOMMATE_BUILD_APP=ON
cmake --build build/windows
(cd build/windows && cpack)
```

This also downloads [Wintun](https://www.wintun.net), the signed driver that makes the VPN's network interface, and checks that it is the expected file.

The installer is `build/windows/roommate-app-AMD64.exe`, for x86-64 computers.

## Install

Copy the installer to the Windows computer and run it. It is not signed, so Windows warns about an unknown publisher: choose **More info**, then **Run anyway**. Keep the suggested folder: the service accepts only a folder in **Program Files**, where other programs cannot replace its files.

The background service starts at once, and each time the computer starts. It does not connect until you ask it to.

To update, run a newer installer over the old version.

## Connect

1. Open **Roommate** from the Start menu.
2. Paste the link and choose **Add**, or choose **Open File…**. You can also click the link: it opens the app.
3. Windows asks for an administrator's approval. The profile decides where the computer's traffic goes, so adding or removing one needs an administrator.
4. Turn the switch on.

The settings are the same as in [Roommate for Linux](README.md#connect). Roommate also has an icon in the notification area: connect and disconnect from its menu.

## What it changes in Windows while connected

| What | Why |
|---|---|
| A network interface called **Roommate**, with routes | Carries the traffic that goes through the VPN |
| A name resolution rule (NRPT) for all names | Windows may ask the DNS servers of several networks at once; the rule sends every lookup through Roommate |
| A block on IPv6 outside the VPN, if the server gives no IPv6 | Traffic would otherwise go around the VPN |
| A block on DNS (port 53) outside the VPN, only when everything goes through it | The same, for programs that ask a DNS server themselves |

Disconnecting undoes all of it. If the service is killed, Windows starts it again and it first removes what was left. The blocks end with the service in any case.

## Who can use it

| Action | Who |
|---|---|
| Connect, disconnect, change settings | The person signed in at the computer, also through Remote Desktop |
| Add or remove a profile | An administrator |

The profile, with its secret, is in the folder `Data` beside the program, which only administrators and the system can read. The service never gives the secret back to the app.

## If something goes wrong

| What you see | What to do |
|---|---|
| The app says that the service is not running | Open **Services**, choose **Roommate VPN**, then **Start** |
| It does not connect | Read the message under the switch, then **Settings** → **Diagnostics** |

## Uninstall

Open **Settings** → **Apps**, find **Roommate** and choose **Uninstall**. This disconnects and also deletes the profile.

## If you pass the installer on

It contains Qt under the LGPL and Wintun under a licence of its own. The texts are in the folder `licences` beside the program. Leave them there, and leave `wintun.dll` as it is.
