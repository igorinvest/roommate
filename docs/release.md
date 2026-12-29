# Release under your own name

This guide is for a company or a person who gives the Roommate app and server to other people. Everything here is done before you build. To run a server for yourself, follow [Server](server.md) instead.

> [!IMPORTANT]
> The app needs a **paid Apple Developer account**, even to try it on your own device. With a free account it builds, but the system does not start the VPN.

## 1. Choose the services

The app has no list of services in it. It shows the list of the server it connects to, so you can change the list at any time without a new version of the app.

A new server gets its first list from the server program, which takes it from a file when you build it. `ROOMMATE_CATALOG` names that file:

| Value | A new server lists |
|---|---|
| `config/catalog.toml` | Two example sites. This is the default. |
| `config/catalog-empty.toml` | Nothing. The program then contains no site names. |
| The full path of your own file | Your services, in the [catalog format](configuration.md#catalog-format). |

For example, to build the server package without any sites:

```sh
cmake --preset release -B build/pkg -DROOMMATE_CATALOG=config/catalog-empty.toml
cmake --build build/pkg -j "$(getconf _NPROCESSORS_ONLN)"
cd build/pkg && cpack
```

With an empty list nothing goes through the VPN, and `sudo roommated status` warns about it. After you install the server, do one of these:

- **Add services** to `/etc/roommate/catalog.toml`, then run `sudo roommated reload`.
- **Send everything through the VPN:**

  ```sh
  sudo roommated config set routing.mode full
  sudo roommated restart
  ```

Servers that already have a list keep it when you install a new build.

## 2. Make the app yours

| What | Where |
|---|---|
| Team and bundle ID | `Config/Roommate.local.xcconfig`; see [Build and run](../apps/Roommate%20Swift/README.md#build-and-run) |
| The app's name | `PRODUCT_NAME` and `INFOPLIST_KEY_CFBundleDisplayName` in `Config/App.xcconfig`, and `INFOPLIST_KEY_CFBundleDisplayName` in `Config/Tunnel.xcconfig`. Texts inside the app also say "Roommate". |
| Icon and logo | `Assets.xcassets` in the app's folder; [`docs/brand`](brand/README.md) explains how they are made |

For the Android app, see [Build it under your own name](../apps/Roommate%20Android/README.md#build-it-under-your-own-name).

`Config` is in `apps/Roommate Swift`. Keep the [licence](../LICENSE) with what you give out: Apache-2.0 asks for it, and it does not give you the right to use the project's name as your own brand. The libraries in `third_party` have licences of their own.

## 3. Know what the app contains

You may need these facts when you publish the app:

- **Data:** the app sends no usage or crash reports. [Security](../SECURITY.md#what-is-stored-and-logged) lists what the server and the app store.
- **Notices:** the app has no privacy policy link and no screen about data. If you need them, add your own.
- **Encryption:** the app contains its own encryption library, BoringSSL, besides the one in the system.
