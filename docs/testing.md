# Tests

This page says what the tests cover, how to run them, and when a change needs a new one. It is for people who change the code.

| Tests | What they cover | Run |
|---|---|---|
| `tests/unit` | One part at a time. The parts of `roommated` build only on Linux. | `ctest --test-dir build/debug -LE e2e` |
| `tests/browser` | The browser extension's link and choice of sites. Needs Node.js. | `ctest --test-dir build/debug -R browser_extension` |
| `tests/e2e` | A real server and client in separate Linux network namespaces, with websites and DNS servers of their own. Needs root. The extension's part runs in a real Chromium and is skipped without `nodejs`, `chromium` and `libnss3-tools`. | `sudo ctest --test-dir build/debug -L e2e` |
| `tests/fuzz` | The parsers that read messages from the network, and the requests to the Linux app's service. | Build with the `fuzz` preset |

Build the tests with:

```sh
cmake --preset debug
cmake --build build/debug -j "$(getconf _NPROCESSORS_ONLN)"
```

The end-to-end tests show that things work. The unit tests show that wrong things are refused, so a unit test covers one of these:

- **What must fail:** bad input, a wrong key or certificate, a damaged message, a limit that is reached. One correct example stands next to the bad ones, because a check that refuses everything would pass as well.
- **What can be wrong without an error:** traffic counts, padding sizes, matching a name to a service.
- **What the end-to-end tests do not run:** the parts for Apple systems and most of the server manager.

No test runs the window of the Linux app. The end-to-end tests run its service. After a change to the window, start the app and look.

On Windows the end-to-end tests do not run. A build with `-DROOMMATE_BUILD_TESTS=ON` makes the unit tests, which also run under Wine. The tunnel, DNS and the installer have to be tried on a Windows computer.

The Android app has tests of its own rules: `./gradlew :app:testDebugUnitTest` in `apps/Roommate Android`. Its screens and its VPN have to be tried on an emulator or a phone.

A unit test is not needed when an end-to-end test would find the same mistake, or when it only checks the wording of a message.

`tests/data` holds the first messages of real Chrome connections. The client's own messages are compared with them.
