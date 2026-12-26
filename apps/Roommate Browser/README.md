# Roommate for Chrome

A browser extension that opens websites through your Roommate server, without the Roommate app. It works in Chrome and in other browsers made from Chromium, such as Edge and Brave, on Windows, Linux and macOS.

It covers websites in that browser only. Calls and other programs do not go through the server; for those, use the [app](../Roommate%20Swift/README.md).

## What you need

- A server with the [relay](../../docs/server.md#let-browsers-connect-without-the-app) turned on.
- Chrome 123 or later.

## Install

1. Put the extension together. This copies files into `build/browser/chrome`; nothing is compiled.

   ```sh
   "apps/Roommate Browser/build.sh" chrome
   ```

2. Open `chrome://extensions` and turn on **Developer mode**.
3. Choose **Load unpacked**, and then the folder `build/browser/chrome`. Keep the folder: Chrome reads the extension from it.
4. On the server, print the user's link. It is the last line, after `link =`:

   ```sh
   sudo roommated user relay alice
   ```

5. Click the Roommate button in Chrome's toolbar, paste the link, and choose **Add server**.

After an update, run `build.sh` again and click the reload button of the extension on `chrome://extensions`.

## Use

- **The switch** turns it on and off. While it is off, all sites open directly.
- **Sites:** when the server serves only listed services, you see its list and can switch each one off. When it serves any site, choose **All sites** or enter your own.
- **Private windows** do not use the server until you allow it: **Change** opens the page where you turn on **Allow in Incognito**.
- **When the server is down,** the sites that go through it do not open. They never open directly instead.

Sites that go through the server are always opened with `https://`. A site that has only `http://` does not open.

With **All sites**, your local network still opens directly, and calls in web pages may not work.

## What it may do, and why

| Chrome's permission | Why |
|---|---|
| Proxy | To send sites to the server |
| All sites, web requests | To give the server your key when it asks, and to open a page again that came before the sign-in |
| Privacy | To stop calls from going around the server when all sites are on |
| Rules for requests | To change `http://` to `https://` |
| Storage, alarms | To keep the link and your choices, and to ask for the server's list once an hour |

It does not read or change pages, and it talks to no one but your server. The link is stored in Chrome's profile, unencrypted: whoever can read your files can use the server as you.

## How it is divided

| Folder | What is in it |
|---|---|
| `common` | Everything that is the same in every browser: the window, the link, the choice of sites, talking to the server |
| `chrome` | What only Chrome does its own way: the proxy setting, the sign-in, the manifest |

Another browser needs a folder of its own beside `chrome`, with a `manifest.json` and a `background.js`. What `background.js` must provide is listed at the top of `common/main.js`.
