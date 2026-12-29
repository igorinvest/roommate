# Roommate for macOS and iOS

A native app (SwiftUI) for macOS, iPhone and iPad, with a packet tunnel extension (Network
Extension). One app target and one extension target build for both platforms. The tunnel runs the
C++ client in `src/client`.

The repository ships source only. Whoever builds the app signs it under their own Apple
Developer account and bundle ID; nothing in the project names a person or a team.

## What you need

- Xcode 16 or later; the app runs on macOS 13+ and iOS 17+
- CMake (`brew install cmake`), and the submodules: `git submodule update --init --recursive`
- A paid Apple Developer account. Packet tunnels need the Network Extensions capability, which
  free accounts do not have. Without one the app builds, but the system will not start the tunnel.
- For iOS, a real iPhone or iPad: the simulator cannot run packet tunnels.

## Build and run

1. Create `Config/Roommate.local.xcconfig` (git ignores it) with your team and bundle ID:

   ```
   DEVELOPMENT_TEAM = ABCDE12345
   ROOMMATE_BUNDLE_ID = com.yourcompany.roommate
   ```

   The extension gets `$(ROOMMATE_BUNDLE_ID).tunnel`.

2. Open `Roommate VPN.xcodeproj`, choose **My Mac** or your iPhone as the destination, and run
   the **Roommate VPN** scheme. The first build for each platform also builds the C++ client
   (`Scripts/build-core.sh`), which takes a few minutes.

Leave the Signing & Capabilities tab alone. If you pick a team there, Xcode writes it into the
shared project file. `tools/check-private.sh` (used as a pre-commit hook) refuses such a commit.

To check that everything compiles without an account:

```
xcodebuild -project "Roommate VPN.xcodeproj" -scheme "Roommate VPN" -destination "platform=macOS" CODE_SIGNING_ALLOWED=NO build
xcodebuild -project "Roommate VPN.xcodeproj" -scheme "Roommate VPN" -destination "generic/platform=iOS" CODE_SIGNING_ALLOWED=NO build
```

## Connect

1. Get an import link or a configuration file from the server's operator. If you run the server
   yourself, add it under **I run my own server**, then add a user for this device.
2. On the first screen, paste the link and choose **Add**, or choose **Open File…**.
3. Turn the VPN on. The first time, the system asks you to allow the VPN configuration.

**Send through Roommate** sets whether everything goes through the VPN or only chosen services.
**Connection** shows the ways in that the server offers. If one does not work on your network, try
another. In **Servers** you can add more servers and use
[several at once](../../docs/several-servers.md).

## Layout

| Path | What |
|---|---|
| `Roommate VPN/` | The app: main screen, menu bar item (macOS), import, services, settings, diagnostics |
| `RoommateTunnel/` | The packet tunnel provider: runs the client and connects it to the system's packets |
| `Shared/` | The saved configuration and the app ↔ tunnel messages, in both targets |
| `Config/` | Build settings, entitlements (macOS and `-iOS`) and the extension's Info.plist |
| `Scripts/build-core.sh` | Builds `src/platform/app` (the C interface, `tunnel.h`) and its dependencies into one static library |

The profile is kept in the system's VPN configuration (`providerConfiguration`), so the tunnel can
start from System Settings without the app.

## Distribution

iOS: TestFlight or the App Store, under your account. To change the name, icon and list of services,
see [Release under your own name](../../docs/release.md).

macOS:
A development build runs on Macs registered to your account. To give the app to others outside
the Mac App Store, sign it with a Developer ID, which needs the tunnel as a *system* extension
(`packet-tunnel-provider-systemextension`) instead of an app extension. That is a later step.
