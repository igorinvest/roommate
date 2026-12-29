# Build packages

This guide makes the server's Debian package on one machine, so that you can copy it to a server and install it there. To build and install on the same machine, follow [Server](server.md#1-build-and-install) instead. The app for Linux has a package of its own: see [Roommate for Linux](../apps/Roommate%20Qt/README.md). For the Windows installer, see [Roommate for Windows](../apps/Roommate%20Qt/Windows.md).

The server package:

| Package | Contents |
|---|---|
| `roommate-server_<arch>.deb` | `roommated`, its systemd services, network scripts, and the configuration folder `/etc/roommate/` |

`<arch>` is `amd64` for x86-64 machines (most rented servers) or `arm64` for ARM machines.

## What you need

A Debian 13 machine to build on: a real computer, a virtual machine, or a container. A package installs on systems with the same or a newer C library as the machine that built it, so a Debian 13 build installs on Debian 13 and Ubuntu 24.04 or newer, but not on Debian 12 or Ubuntu 22.04.

On a Mac, run Debian 13 in a virtual machine. With [Lima](https://lima-vm.io), `tools/vm.sh shell` opens a shell in the repository inside a VM named `vpn-dev` (set `ROOMMATE_VM` to use another name).

Install the build tools:

```sh
sudo apt install git cmake clang patch dpkg-dev
```

Get the source with its libraries:

```sh
git clone --recursive https://github.com/igorinvest/roommate roommate
cd roommate
```

## Packages for the same kind of machine

When the build machine and the target are both x86-64, or both ARM:

```sh
cmake --preset release -B build/pkg
cmake --build build/pkg -j "$(getconf _NPROCESSORS_ONLN)"
cd build/pkg && cpack
```

The package, `roommate-server_*.deb`, is in `build/pkg`.

## x86-64 packages on an ARM machine

An ARM build machine, such as a VM on an Apple silicon Mac, can make `amd64` packages. First add the x86-64 C and C++ libraries, the x86-64 tools, and the `lld` linker, once:

```sh
sudo dpkg --add-architecture amd64
sudo apt update
sudo apt install lld binutils-x86-64-linux-gnu libc6-dev:amd64 libstdc++-14-dev:amd64 libgcc-14-dev:amd64
```

Then build with the toolchain file:

```sh
cmake --preset release -B build/pkg-amd64 -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchain-linux-amd64.cmake
cmake --build build/pkg-amd64 -j "$(getconf _NPROCESSORS_ONLN)"
cd build/pkg-amd64 && cpack
```

Check the result:

```sh
dpkg-deb -f roommate-server_amd64.deb Package Architecture Depends
```

`Architecture` should say `amd64`.

## Install on the target

First copy the package from the build machine to the target. For a server at `203.0.113.5` (use your server's address or host name), run this on the build machine:

```sh
scp roommate-server_amd64.deb root@203.0.113.5:/tmp/
```

Then, logged in to the target (`ssh root@203.0.113.5`), install it with `apt`, which also installs what it depends on (for the server: `nftables`, `systemd`, `iproute2`, `kmod` and `procps`, which most servers already have):

```sh
apt install /tmp/roommate-server_amd64.deb
roommated user add NAME --server 203.0.113.5
```

Give `apt` a path to the file, such as `/tmp/…` or `./…`. With only a file name, `apt` looks for a package of that name in its lists and reports `Unable to locate package`.

The server makes its configuration and starts during installation; the second command adds the first user and prints their link. You can also manage the server from the Roommate app (**Servers → Add Server**). Continue with [Server](server.md#2-add-the-first-user).

To install a newer build over the old one, use `apt install --reinstall /tmp/roommate-server_amd64.deb`. Every package has the same version number, so without `--reinstall` `apt` says that it is already installed and changes nothing. Settings in `/etc/roommate/` stay. To remove the server, run `apt remove roommate-server`; see [Update and uninstall](server.md#update-and-uninstall).
