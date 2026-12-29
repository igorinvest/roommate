# Roommate for Android

An app that connects an Android phone or tablet to a Roommate VPN server. It needs Android 10 or later.

This app cannot manage servers. For that, use the `roommated` commands or [Roommate for macOS and iOS](../Roommate%20Swift/README.md).

**Not tested yet on a real phone.** It was tried on emulators with Android 10 and 17. Battery use, long sleep and real mobile networks have not been checked.

## What you need

- A computer with a JDK (Java 17 or later), `git` and `patch`, and about 7 GB of free space
- The Android SDK, from [Android Studio](https://developer.android.com/studio) or its [command-line tools](https://developer.android.com/studio#command-line-tools-only). You accept Google's licence when you install it.
- An import link or a configuration file from the server's operator. If you run the server, [add a user](../../docs/server.md#2-add-the-first-user) for this device.

Install these parts of the SDK:

```sh
sdkmanager "platform-tools" "platforms;android-37.2" "build-tools;37.0.0" "ndk;29.0.14206865" "cmake;4.1.2"
```

## Build and install

Get the source with its libraries:

```sh
git clone --recursive https://github.com/igorinvest/roommate roommate
cd "roommate/apps/Roommate Android"
```

Tell the build where the SDK is, and build:

```sh
export ANDROID_HOME="$HOME/Android/Sdk"    # on a Mac: "$HOME/Library/Android/sdk"
./gradlew :app:assembleDebug
```

The first build also builds the C++ client and takes several minutes. The app is then in `build/android/app/outputs/apk/debug/app-debug.apk`, counted from the top folder of the source.

To install it, turn on **USB debugging** in the phone's developer options, connect the phone, and run:

```sh
./gradlew :app:installDebug
```

## Build it under your own name

A debug build is signed with a key that only your computer has. To give the app to others, sign it with a key of your own. Android accepts an update only if it has the same app ID and the same key, so keep a copy of the key.

1. Make a key:

   ```sh
   keytool -genkeypair -keystore my.jks -alias roommate -keyalg RSA -keysize 4096 -validity 10000
   ```

2. Create `roommate.properties` next to this file. Git ignores it.

   ```
   applicationId=com.yourcompany.roommate
   versionCode=1
   versionName=1.0
   storeFile=my.jks
   storePassword=...
   keyAlias=roommate
   keyPassword=...
   ```

3. Run `./gradlew :app:assembleRelease`. The app is in `build/android/app/outputs/apk/release`. Raise `versionCode` for every new version.

## Connect

1. Open the import link on the phone, or open **Roommate** and paste the link or choose **Open file…**. Then choose **Add**.
2. Turn the switch on. The first time, Android asks whether Roommate may be the VPN.

In **Settings → Traffic**, choose what goes through the VPN:

| Choice | What happens |
|---|---|
| **Chosen services** | Only the services you pick from the server's list. After you turn a service on or off, it can take up to half a minute until the change works. |
| **Chosen apps** | Everything the apps you pick send. Other apps go directly. |
| **Everything** | All traffic from the device |

A server offers either a list of services or everything. The app tells you if your choice does not fit the server.

In **Settings → Servers** you can add more servers and use [several at once](../../docs/several-servers.md). Their lists of services then decide what goes where, instead of the choice above.

You can also connect from a **quick settings tile**, and disconnect from the notification.

To stay connected at all times, open Android's VPN settings, choose the settings of Roommate, and turn on **Always-on VPN**. With **Block connections without VPN**, nothing leaves the device while Roommate is not connected.

## Good to know

- **Private DNS:** if you set a Private DNS provider by name in Android's settings, Android asks that provider for all names, and **Chosen services** may not work. The app warns you. Set Private DNS to automatic.
- **A server in your own home network:** Android 17 does not let apps reach addresses in the local network without a permission that this app does not ask for yet. Use the server's public address.

## Layout

| Path | What |
|---|---|
| `app/src/main/java/org/roommate/app` | The app: `RoommateVpnService` runs the VPN, `Core` calls the C++ client, the `…Screen` files are the screens |
| `app/src/test` | Tests of the rules for what the user chooses: `./gradlew :app:testDebugUnitTest` |
| `../../src/platform/android` | The bridge between the app and the C++ client |
