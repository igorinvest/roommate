# Manage a server from programs

This page is for scripts and programs that run `roommated` commands. The Roommate app manages servers this way.

## Exit codes

Every `roommated` command ends with one of these exit codes:

| Code | Meaning |
|---|---|
| 0 | Done. |
| 1 | Wrong command or option, or an unknown setting name. |
| 2 | The configuration, or a file it names, is missing or wrong. The message names the setting. |
| 4 | Something failed while running: a file could not be written, or some ranges could not be downloaded. |

## JSON output

`user`, `config`, `catalog`, `status` and `selftest` take `--json`: the command then prints one JSON object on one line to standard output, and keeps the exit codes above. An error is printed as

```json
{"error":{"key":"tunnel.mtu","message":"expected a number from 576 to 9000","file":"/etc/roommate/server.toml"}}
```

where `key` is the setting the error is about, or empty. Commands that change users, services or ranges add `"applied":{"state":…,"closed":N,"text":…}`, with `state` one of `applied`, `not_running` (the server takes it when it starts), `by_hand` (no control socket), `refused` or `unreachable`; with the last two the change is saved and the exit code is 4.

`user relay NAME --json` prints what a browser needs for the [relay](server.md#let-browsers-connect-without-the-app): `name`, `server`, `port`, `user`, `password`, `sign_in_host` and `link`, which holds the same for the browser extension.

## A key that runs only `roommated`

A program that manages the server over SSH can use a key that runs only `roommated` commands. Add it to the login account's `~/.ssh/authorized_keys` like this:

```
command="/usr/sbin/roommated remote",restrict ssh-ed25519 AAAA... roommate-app laptop
```

With that key, the SSH command must be `roommated SUBCOMMAND ...` (`user`, `config`, `catalog`, `status`, `selftest`, `setup`, `reload` or `restart`) or `id -u`; anything else is refused, and the key cannot open a shell or forward ports. It cannot choose the configuration file (`-c`) or change settings that name files (such as `server.users`). Use it with the `root` login: it does not run `sudo`. To use another configuration file, put it in the key's command: `command="/usr/sbin/roommated -c /etc/roommate/other.toml remote"`.

## Several commands at once

Commands that change files wait up to 5 seconds for one another, so two of them at once cannot undo each other's change; after that they fail with `busy` (exit code 4). The lock is `server.toml.lock` next to the configuration (`ranges.toml.lock` for `catalog refresh`).

## Log for scripts

Set `format = "kv"` in `[log]`. Each log line then starts with `event=NAME`, followed by `key=value` fields.
