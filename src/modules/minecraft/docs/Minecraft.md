# Minecraft

Connects the bot to a Minecraft server: who's on, linked accounts that are
allowlisted, DMs when friends join, a feed of what happens on the server, a
two-way chat bridge, and for the admins starting, stopping, restarting, the
console, moderation, settings and game rules.

Added 2026-12-11. The catalog of what the management protocol can do, and
which of it was worth building, is
[docs/modules/Minecraft_Plan.md](../../../../docs/modules/Minecraft_Plan.md).
The useful features came first; the fun ones are still to be chosen from §6
there.

## 1. Why

The Minecraft servers run at home, and everything about them was
done over SSH: who's on, allowlisting a friend, restarting after an update.
Minecraft 1.21.9's management protocol makes most of that a WebSocket call,
and Discord is where the players already are.

## 2. Who can do what

Only **trusted servers** see Minecraft: those in `trusted_guilds` in
config.json. Elsewhere both commands refuse.

- **`/mc`**: anybody in a trusted server.
- **`/mcadmin`**: shown to Administrators by default, and refused unless the
  user is an administrator of a trusted server, or in `trusted_users`
  (`bootstrap::is_trusted`). Linking an account never makes anybody an
  operator.

## 3. Behaviour

### 3.1 `/mc`

| Subcommand | |
|---|---|
| `status` | Up or down, the version, who's on and for how long; with lati-core, TPS, tick time, uptime, the day, time of day and weather. When the management server can't be reached and there is a control command, its `status` tells stopped from starting. The only public reply. |
| `link name` | Links a Minecraft account to you and allowlists it (§3.3). |
| `unlink name` | Unlinks one of yours, and takes it off the allowlist. |
| `accounts` | Your linked accounts. |
| `watch [player]` | A DM when they join; without a player, when anyone does (§3.4). |
| `unwatch [player]`, `watches` | Stop one; list yours. |

### 3.2 `/mcadmin`

| Subcommand | |
|---|---|
| `start` | Runs the control command's `start`. Refused when the server is already running. |
| `stop` | Warns whoever's on, then `minecraft:server/stop`. The server stays stopped: systemd only restarts it on failure, and the management server goes with it, so `start` brings it back. Without a connection, the control command's `stop`. |
| `restart [reason]` | With lati-core, `lati-core:server/restart`: it warns at 30 s, 10 s and 3-2-1, stops cleanly, and exits 75 for systemd to start it again. Without it, a warning and the control command's `restart`. |
| `save` | `minecraft:server/save`, flushing. |
| `command command` | A console command over RCON, with its output (§5.3). |
| `kick player [reason]`, `ban player [reason] [hours]`, `unban player`, `bans` | Moderation. A ban's source is "Discord: <name>"; `hours` sets when it expires. |
| `setting [name] [value]` | Without both, every setting below with its value; with both, changes one (§3.5). |
| `gamerule [rule] [value]` | Without both, every rule or one rule's value; with both, changes it. Rules are completed from the server's own list. |
| `feed [channel] [bridge]` | Where this server's feed goes; no channel turns it off. With `bridge`, what's said in that channel goes into the game. |
| `livestatus` | Posts a status message here that edits itself (§4.3), replacing this server's last one. |
| `link user name`, `unlink name`, `accounts` | Linking for somebody else; unlinking anybody's; every link. |

Every reply is private. Each action is logged with who asked.

### 3.3 Linked accounts

A Discord user may link several accounts; an account belongs to one user.
The name is looked up with Mojang's API
(`api.mojang.com/users/profiles/minecraft/<name>`) for its UUID, so a
rename later doesn't lose it, and so a typo is caught before anything is
allowlisted. Then `minecraft:allowlist/add` with the id and name.

- The server down: the link is kept, and every linked account missing from
  the allowlist is added when the bot next connects to a started server, or
  the server next starts. That is also how "everyone is allowlisted" stays
  true.
- An account seen joining under a new name is renamed.
- Unlinking takes the account off the allowlist. If the server can't be
  reached, the reply says so, and how an admin can do it.
- Leaving the Discord server changes nothing.

### 3.4 Watches

`minecraft_watches` holds who wants a DM, about whom (lower case), or about
anyone. A join DMs each watcher, except about their own linked accounts, and
at most once in 10 minutes per watcher and player, so a flaky connection
doesn't spam. DMs that Discord refuses are logged and dropped.

### 3.5 Settings

The ones worth changing from Discord, each with its own kind of value:
`difficulty`, `motd`, `game_mode`, `force_game_mode`, `max_players`,
`view_distance`, `simulation_distance`, `pause_when_empty_seconds`,
`player_idle_timeout`, `allow_flight`, `use_allowlist`, `enforce_allowlist`,
`spawn_protection_radius`. True and false are also on/off, yes/no, 1/0.
Left out on purpose: `autosave`, `status_replies`, `hide_online_players`,
`accept_transfers`, `status_heartbeat_interval`,
`operator_user_permission_level`, `entity_broadcast_range`, and the IP bans,
which would put players' addresses in Discord.

## 4. The feed

### 4.1 What it says

To each trusted server's feed channel, silently (no notifications):

- the server up (`server/started`) and stopping (`server/stopping`);
- joins, and leaves with how long they were on;
- with lati-core: chat (`**<Steve>** hi`, `/me` as `* **Steve** waves`),
  deaths, advancements as the game announces them, and restarts it
  schedules, with their reason;
- a world upgrade after an update, as one message that edits itself with a
  progress bar, at most every 5 seconds;
- contact lost without the server saying it was stopping, after a minute
  (it may have crashed), and contact back.

Everything from the game is escaped: no markdown, and no `@` that pings.

In chat, `:name:` becomes that emote when the bot has a copy of one by that
name (`render_chat_text`), so players can use the servers' emotes. The
copies are linkstats' (its `emoji_catalog`, Link_Stats.md §10.4), matched
on the emote's original name, in any case. A name the bot has no emote for
stays as written; without linkstats, every one does.

### 4.2 The chat bridge

With `bridge` on, a message in the feed channel from a person (not a bot or
webhook) goes into the game as `[Discord] name: text`, mentions as names,
one line, at most 256 characters. Through lati-core's styled message when
the server has it, the tag in Discord's blurple; otherwise vanilla's plain
system message. Nothing is sent when nobody is on.

### 4.3 The live status message

`/mcadmin livestatus` posts the status and keeps it current: within 5
seconds of a join, leave, start or stop (one edit for a burst), and every
minute for the performance and durations. A deleted message is forgotten.

## 5. How it talks to the server

### 5.1 The management protocol

JSON-RPC 2.0 over a WebSocket (`websocket_transport`, ixwebsocket over the
bot's OpenSSL), with `Authorization: Bearer <secret>`. DPP's own WebSocket
client can't send that header. With `wss://`, the certificate in
`management_certificate` is the only one trusted. The server's name is
checked against it, except when the URL's host is an IP address, as main's
is: ixwebsocket compares the host with a certificate's DNS names only, so an
address in its IP names would fail. Main's certificate is self-signed and
can't sign others, so pinning it is the check (`checks_server_name`).

- Connecting waits for Discord's `ready`, then reconnects by itself, waiting
  from 1 up to 30 seconds between tries; a server that's down is logged
  once.
- Calls are positional (`params: [value]`), each with a 10-second deadline
  that `the Minecraft call sweep` enforces. A closed connection fails every
  waiting call at once.
- On connecting: `rpc.discover`, to know which of lati-core's methods are
  there; `minecraft:server/status`; and with the server started, the game
  rules and the allowlist (§3.3).
- `the Minecraft refresh` reads the status again every minute, in case a
  notification was missed, and lati-core's performance and world.

### 5.2 Notifications

Each notification's one param comes in an array, `params: [value]`; by name
is read too. Used: `server/started`, `stopping` and `status`, `players/joined`
and `left`, `world/upgrade_*`, `gamerules/updated`, and lati-core's
`players/chat`, `died` and `advancement` and `server/restart_scheduled`.

### 5.3 RCON

The protocol can't run a command, so `/mcadmin command` uses RCON: one
connection per command, on a thread of its own. It logs in, sends the
command, then a packet of an unknown type; the server's "Unknown request"
answer to that marks the end of the command's output, however many packets
it took. Formatting codes are taken out. RCON is plaintext, so only the
bot's own host should be let through to its port.

### 5.4 The control command

The protocol can stop the server but never start it: the management server
is part of the server. `control_command` is a program and its arguments,
split on spaces and never given to a shell, with `{action}` replaced by
`start`, `stop`, `restart` or `status`. In the deployment it is an SSH
forced command into the Minecraft host (`mc-remote`), which allows exactly those four actions
for an existing instance. `status` prints the unit's state (`active`,
`inactive`, `activating`, `failed`) and always exits 0; the others exit 0
when they worked. It runs on a thread of its own, for up to 150 seconds,
since stopping waits for the world to save.

## 6. Configuration

`minecraft` in config.json:

| Key | |
|---|---|
| `name` | What the server is called, and the end of its environment variables. `main`. |
| `management_url` | `wss://<minecraft-host>:25585`. Empty: idle. |
| `management_certificate` | A PEM file of the certificate to trust. |
| `rcon_address` | `<minecraft-host>:25575`. Empty: no `/mcadmin command`. |
| `control_command` | e.g. `ssh -i … mc-control@<minecraft-host> {action} main`. Empty: no starting. |

Secrets come only from the environment: `MINECRAFT_SECRET_<NAME>` and
`MINECRAFT_RCON_PASSWORD_<NAME>` (`MAIN` for main), both masked in the log
channel.

Per Discord server, in `guild_settings`: `minecraft.feed_channel`,
`minecraft.bridge`, and `minecraft.status_message` (`channel/message`).

Tables: `minecraft_accounts` (uuid, user, name, when and by whom linked) and
`minecraft_watches` (user, player or empty).

One Minecraft server for now; the server's name runs through everything, so
a second one is a list in the config away.
