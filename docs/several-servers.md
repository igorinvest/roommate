# Several servers in one app

You can add several servers to an app and use them at once. This page says which site goes to which server, and what happens when one of them is down. It is for people who use the apps. The servers need no change, and they do not know about each other.

Each server has a **list of services**, and the app sends each site to a server that has it on its list. A server can also carry everything instead of a list.

## Add the servers

1. Open **Settings** → **Servers** and add each server with its own import link or file.
2. Put them in order. The one at the top is first.
3. Turn each server on or off. Up to five can be on, on an iPhone or iPad three.

Adding a link for a server that is already there replaces its profile.

## Which server a site goes to

| The site is on the list of | It goes |
|---|---|
| One server | To that server |
| Several servers | To the first of them in your order |
| No server | Directly, without the VPN. If one of your servers carries everything, to that one |

Only services that are turned on count. You choose them for each server in **Settings** → **Traffic**.

For example, server A has a video site and a wiki, and server B has the wiki and a bank. A is first. The video site and the wiki go to A, the bank goes to B, and all other sites go directly.

### A server that carries everything

Put it last. It then gets every site that the servers above it do not have. The servers below it are used only while it is down, so if it is first, the app uses only this one.

## When a server is down

- The next server that has the site takes over. This usually takes less than a minute, and up to about three if the server vanished without closing its connections. When the first one is back, new connections go to it again.
- If no other server has the site, it does not open. It never goes directly.
- A site sees a different address after such a change and may ask you to sign in again. To avoid that, turn off **May take over from others** for a server.

The app learns a server's list the first time it connects to it. Before that it does not know which sites belong there, so they go as if this server were not in your order: to another server that has them, or directly. The app says so.

## What is different with several servers

- **Everything** and **Chosen services** are not a choice any more: the lists decide. On Android, **Chosen apps** is not available either.
- The device has only an IPv4 address inside the VPN, also when a server offers IPv6.
- Each server's way in, QUIC, and streams or tunnel are its own. Choose the server at the top of **Settings** → **Connection**.
