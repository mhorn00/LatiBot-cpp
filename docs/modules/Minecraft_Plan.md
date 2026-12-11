# Minecraft: what the management protocol can do, and what LatiBot should do with it

A catalog of the Minecraft Server Management Protocol, and a verdict on each
piece: build it into LatiBot, maybe, or leave it alone. Then the features
worth building, grouped into useful, fun and funny.

Written 2026-12-10, with the homelab's details as of that day (§2);
decided 2026-12-11 (§8). Some of §2 changed with those decisions: see §8.

Source for the protocol: the Minecraft Wiki's
[Minecraft Server Management Protocol](https://minecraft.wiki/w/Minecraft_Server_Management_Protocol)
page (marked work in progress there). A running server describes itself
exactly with `rpc.discover`, which is the authority for its version.

---

## 1. The protocol in one page

- **Transport.** JSON-RPC 2.0 over a WebSocket, `ws://host:port` (or `wss`
  with TLS). One JSON text frame per call. The server pushes notifications
  over the same socket.
- **Turned on** in `server.properties`:

  | Key | Default | Notes |
  |---|---|---|
  | `management-server-enabled` | `false` | |
  | `management-server-host` | `localhost` | Bind address. Must be reachable from LatiBot. |
  | `management-server-port` | `0` | `0` picks a random port: set a fixed one. |
  | `management-server-secret` | empty | Generated and written back if empty. 40 alphanumeric characters. |
  | `management-server-allowed-origins` | empty | Checked against the `Origin` header (browsers). Since 1.21.11. |
  | `management-server-tls-enabled` | `true` | Needs a PKCS12 keystore. |
  | `management-server-tls-keystore` / `-password` | | Password also from `MINECRAFT_MANAGEMENT_TLS_KEYSTORE_PASSWORD`. |

- **Auth.** `Authorization: Bearer <secret>` on the upgrade request, or
  `Sec-WebSocket-Protocol: minecraft-v1,<secret>`. A wrong one gets 401.
- **The secret is full admin.** It can op people, ban, change the allowlist
  and stop the server. LatiBot holding it means LatiBot's permission checks
  are the only thing between a Discord member and those.
- **Versions.** 1.21.9 added it (protocol 1.0). 1.21.11 made it 2.0: game
  rule values became typed (boolean or integer, were strings), added
  `server/activity` and browser auth. 26.2 made it 3.0: the management
  server starts *before* the world loads, so `rpc.discover` and status work
  during startup. 26.3 (3.1) added world-upgrade progress notifications.

### What it cannot do

This matters as much as what it can. The protocol has **no**:

- chat messages, in either direction except LatiBot → game (`system_message`);
- way to run an arbitrary command (`/time`, `/weather`, `/tp`, `/summon`, `/tellraw`);
- deaths, advancements, kills, positions, dimensions, health, inventory, stats;
- world info: time of day, weather, seed, TPS/MSPT, loaded chunks;
- console or log output.

Anything in that list needs another channel: **RCON** (runs any command,
one-way, no events), **tailing the server log** (chat, deaths, advancements
as text), or a **server-side mod/plugin**. §6 notes which ideas need one.

---

## 2. The homelab

As of 2026-12-10, from the homelab session (details in home.example build
logs 9 and 21).

**Where things run.** Both containers are on the same Proxmox host and
bridge (`<bridge>`), with no firewall between them.

| | Container | Address | Notes |
|---|---|---|---|
| Minecraft | <minecraft-container> `minecraft` | 192.0.2.54 | Debian 13. Instances in `/srv/minecraft/<name>/` (ZFS `<pool>/minecraft`) |
| LatiBot | <bot-container> `bots` | 192.0.2.53 | `/path/to/bot/latibot-run`, systemd unit `latibot` |

**Servers.**

- **main**: Fabric 26.3 (Java 25), port 25565, always on, allowlisted.
  The **only one with the management server on**. Mods include the user's
  own **lati-core** (updater, in-game restart), Throwable Brick, No Minecart
  Speed Limit, plus Simple Voice Chat, **BlueMap** (public at map.example
  through the Cloudflare tunnel), Distant Horizons, Carpet, spark, Lithium
  and others.
- **vanilla-example** (26.3, port 25566): a template, not running.
  upgrade-test and staging-26.3 are leftovers, not running.

**main's management server.** `rpc.discover` reports protocol **3.1.0**,
Minecraft 26.3 (protocol 777), 89 methods and notifications: exactly the
catalog in §3 and §4, world-upgrade notifications included.

| Key | Value |
|---|---|
| `management-server-enabled` | `true` |
| `management-server-host` | **`localhost`**: not reachable from <bot-container> today |
| `management-server-port` | `25585` |
| `management-server-tls-enabled` | `false` |
| `management-server-allowed-origins` | empty (fine: only browsers send `Origin`; `mc-api` connects without one) |
| `management-server-secret` | in `/srv/minecraft/main/server.properties` (owned by `minecraft`) |

**What uses it today**, all inside <minecraft-container> over `ws://localhost:25585`:

- `mc-api NAME METHOD [PARAMS]`: a Python CLI, one call per run, reads the
  host, port and secret from that server's `server.properties`.
- `mc-weekly-restart` (timer, Sundays 04:00 America/Chicago, only when
  `/run/reboot-required` exists): a `system_message` countdown from 30
  minutes, skipping ahead when `minecraft:players` is empty; then
  `server/stop`, waits for `minecraft@main` to stop, and reboots the
  container. The server starts at boot.

**Supervision.** systemd template `minecraft@.service`, `Restart=on-failure`,
`RestartForceExitStatus=75` for lati-core's `/latiserver` restart. Managed
with the `mc` command.

**Gotcha: `server/stop` doesn't come back.** It exits Java with 0, so
systemd leaves the unit stopped, and the protocol has no "start" (the server
is gone). Only `mc start main` inside <minecraft-container> starts it again, and <bot-container> has
no path to that.

**Other.** RCON is off. Logs: `journalctl -u minecraft@main` (UTC) and
`/srv/minecraft/main/logs/latest.log`. Backups: hourly ZFS snapshots of
`<pool>/minecraft` (sanoid), and a nightly vzdump of the container's root
disk.

### 2.1 Opening it to LatiBot

LatiBot on <bot-container> needs the socket on the LAN. That's a change to main and
a restart, and it's your call:

- `management-server-host=192.0.2.54` (not `0.0.0.0`), port 25585.
- It's then reachable from the whole LAN **and from Tailscale clients**
  (<vpn-container> advertises 192.0.2.0/24). Not from the internet: there's no port
  forward, and the Cloudflare tunnel only carries BlueMap.
- **TLS, recommended**, since the secret is full admin and anyone on the LAN
  or tailnet could sniff it in plain `ws://`: `management-server-tls-enabled=true`
  with a self-signed PKCS12 keystore. LatiBot then pins that certificate
  (config holds its SHA-256 fingerprint or the PEM). The `*.home.example`
  certificate lives in Caddy on <proxy-container> and isn't involved.
- The secret goes into LatiBot's environment on <bot-container>
  (`/path/to/bot/latibot-run/.env`, `MINECRAFT_SECRET_MAIN`). If it's ever
  regenerated, both places change.

The alternative is to keep it on localhost and run a small forwarder in
<minecraft-container> (an SSH tunnel or `socat` with TLS). That's more moving parts for
nothing that binding to the LAN address with TLS doesn't already give.

### 2.2 lati-core can extend the protocol

In 26.3 the methods and notifications are entries in two built-in
registries, `BuiltInRegistries.INCOMING_RPC_METHOD` and
`OUTGOING_RPC_METHOD` (checked in the 26.3 jar), keyed by identifier. A
Fabric mod registers into built-in registries in `onInitialize` like any
block or item. So **lati-core can add its own `laticore:` methods and
notifications**, which then:

- go over the same socket, with the same secret and TLS;
- show up in `rpc.discover`, so LatiBot sees which ones a server has;
- need nothing new in <minecraft-container>: no RCON, no log tailing, no extra port.

Sending a notification needs the server's notification service, which
probably takes an accessor mixin. Everything §1 says the protocol can't do
becomes possible this way (§6.4), and so does the missing restart.

---

## 3. Catalog of methods

Verdict key: **✓** build into LatiBot · **~** maybe, admin panel only, or
later · **✗** leave alone.

### 3.1 Server — `minecraft:server/...`

| Method | Params → result | Verdict | Use in LatiBot |
|---|---|---|---|
| `status` | → `{started, players[], version{name, protocol}}` | ✓ | `/mc status`, the live status panel, the bot's presence, the LLM's "who's on?" |
| `save` | `flush: bool` → `saving` | ~ | `/mc save` for admins. Little need: autosave is on and ZFS snapshots run hourly. |
| `stop` | → `stopping` | ✗ | On main it **doesn't come back** (§2: exit 0, `Restart=on-failure`, no "start" method), and LatiBot has no way to start it again. Stopping stays with `mc-weekly-restart`. A Discord restart button needs lati-core's restart (§2.2, §6.4). |
| `system_message` | `{message, overlay, receivingPlayers?}` → `sent` | ✓ | The most useful write: Discord → game messages in chat or the action bar, to everyone or to chosen players. The basis of most of §6.2 and §6.3. |

### 3.2 Players — `minecraft:players`

| Method | Params → result | Verdict | Use |
|---|---|---|---|
| `players` | → `Player[]` (`{id, name}`) | ✓ | Who's online. (`status` also has it.) |
| `players/kick` | `[{player, message?}]` → kicked | ✓ | Moderation, and the custom-message kick of §6.3. |

### 3.3 Allowlist — `minecraft:allowlist`

| Method | Verdict | Use |
|---|---|---|
| `allowlist` (get) | ✓ | `/mc allowlist` for admins |
| `allowlist/add`, `/remove` | ✓ | Self-service join requests from Discord (§6.1); removal when someone leaves the Discord server |
| `allowlist/set`, `/clear` | ✗ | Replace or wipe the whole list. Nothing in Discord needs that, and one slip loses it. |

### 3.4 Bans — `minecraft:bans`, `minecraft:ip_bans`

| Method | Verdict | Use |
|---|---|---|
| `bans` (get), `bans/add`, `bans/remove` | ✓ | `/mc ban player reason [duration]` (`expires` makes timed bans free), `/mc unban`, ban list. Source shows as LatiBot plus who did it. |
| `bans/set`, `/clear` | ✗ | Wholesale. |
| `ip_bans` (all) | ✗ | Would put players' IP addresses in Discord. Admins can do this on the server. |

### 3.5 Operators — `minecraft:operators`

| Method | Verdict | Use |
|---|---|---|
| `operators` (get) | ~ | Show who's op, in the admin panel. |
| `operators/add`, `/remove` | ~ | Owner-only if at all. Opping from Discord is a big lever for little gain. |
| `operators/set`, `/clear` | ✗ | |

### 3.6 Server settings — `minecraft:serversettings/<name>` and `<name>/set`

Every one is a get/set pair.

| Setting | Type | Verdict | Use |
|---|---|---|---|
| `difficulty` | peaceful/easy/normal/hard | ✓ | Admin panel; also votes (§6.2) |
| `motd` | string | ✓ | Admin panel; the MOTD-of-the-day of §6.3 |
| `game_mode` | survival/creative/… | ~ | Default mode for new players. Admin panel. |
| `force_game_mode` | bool | ~ | Admin panel |
| `max_players` | int | ~ | Admin panel |
| `view_distance`, `simulation_distance` | int | ~ | Admin panel (performance knobs) |
| `pause_when_empty_seconds` | int | ~ | Admin panel |
| `player_idle_timeout` | int | ~ | Admin panel |
| `allow_flight` | bool | ~ | Admin panel |
| `use_allowlist`, `enforce_allowlist` | bool | ~ | Admin panel. Pairs with §6.1. |
| `autosave` | bool | ✗ | Turning it off from Discord only risks the world. |
| `spawn_protection_radius` | int | ✗ | Rarely changed. |
| `accept_transfers` | bool | ✗ | |
| `status_heartbeat_interval` | int (s) | internal | LatiBot may set it at connect so it gets `server/status` pushes (see §5). |
| `operator_user_permission_level` | int | ✗ | |
| `hide_online_players` | bool | ✗ | |
| `status_replies` | bool | ✗ | Turning it off hides the server from the multiplayer list. |
| `entity_broadcast_range` | int (%) | ✗ | |

### 3.7 Game rules — `minecraft:gamerules`

| Method | Params → result | Verdict | Use |
|---|---|---|---|
| `gamerules` | → `[{key, type, value}]` | ✓ | List them, with their values, in an admin panel |
| `gamerules/update` | `{key, value}` → typed rule | ✓ | Toggle from the panel; the timed "chaos" rules of §6.3 |

Keys are resource ids, and 1.21.11 renamed the rules to snake_case
(`keep_inventory`, not `keepInventory`). Before 1.21.11 values are strings.
Read the list from the server instead of hard-coding it.

### 3.8 Discovery — `rpc.discover`

✓ At connect: log the protocol version, and turn off features whose methods
the server doesn't have, instead of failing later.

---

## 4. Catalog of notifications

All `minecraft:notification/...`.

| Notification | Payload | Verdict | Use |
|---|---|---|---|
| `server/started` | — | ✓ | "Server is up" in the feed channel; update the panel |
| `server/stopping` | — | ✓ | "Server is going down" (say "for an update" when the update flow started it) |
| `server/saving`, `server/saved` | — | ~ | Noisy (every autosave). Only to time a backup message. |
| `server/status` | Server State | ✓ | Heartbeat. Keeps the status panel fresh without polling. |
| `server/activity` | — | ✗ | Network activity marker (1.21.11+). Nothing for Discord. |
| `players/joined`, `players/left` | Player | ✓ | Join/leave feed, playtime tracking, the voice announcements of §6.2. The main source of events. |
| `operators/added`, `/removed` | Operator | ~ | Admin audit log channel |
| `allowlist/added`, `/removed` | Player | ~ | Audit log; also closes a pending join request when someone added it on the server |
| `bans/added`, `/removed` | User Ban / Player | ~ | Audit log |
| `ip_bans/added`, `/removed` | IP Ban / string | ✗ | Carries IPs |
| `gamerules/updated` | Typed rule | ~ | Audit log; announce it when a chaos rule turns on or off |
| `world/upgrade_started`, `_progress`, `_finished`, `_failed` | progress 0–1 | ✓ (26.3+) | A live progress bar in Discord while the world upgrades after an update. Fits the update flow you already have. |

---

## 5. How LatiBot would talk to it

- **A `minecraft` module**, in its own `src/modules/minecraft/`, built with
  `LATIBOT_WITH_MINECRAFT`. It requires no other module, and uses the
  `speech`, `model_tools` and `bot_status` capabilities when they're there.
- **One connection per server**, configured in `config.json`:

  ```json
  "minecraft": {
    "servers": [
      { "name": "main", "url": "wss://192.0.2.54:25585", "certificate_sha256": "…" }
    ]
  }
  ```

  Only main exists today, but a list costs nothing and vanilla-example could
  join later. Secrets come only from the environment, as for the other keys:
  `MINECRAFT_SECRET_MAIN`. Which Discord server sees which Minecraft server,
  and which channel gets the feed, are per-guild settings in the database.
- **A port** `minecraft_rpc` (call a method, subscribe to notifications,
  connected or not) over the socket, so tests run against a mock and replay
  notifications. The JSON-RPC layer is small: ids, a pending-call map,
  timeouts, errors (`-32601` etc.).
- **The WebSocket.** DPP's `websocket_client` writes a fixed handshake with
  no way to add `Authorization` or `Sec-WebSocket-Protocol`, so it can't
  authenticate. The choices:
  1. **IXWebSocket** from Conan Center: client with custom headers, TLS via
     OpenSSL (already a dependency), its own thread. Least work. *Recommended.*
  2. Boost.Beast: heavier dependency.
  3. Patch DPP's handshake to take extra headers: we build DPP ourselves, but
     it's a fork to keep up.
- **TLS.** With a self-signed keystore (§2.1), LatiBot checks the
  certificate against the pinned fingerprint instead of a CA. Plain `ws://`
  stays allowed for a server on localhost.
- **Reconnect** with backoff. The weekly restart reboots the whole
  container, so expect the socket to be gone for minutes. On 26.2+ the
  management server is up before the world, so LatiBot sees the startup and
  the upgrade progress.
- **Heartbeat.** Set `status_heartbeat_interval` (for example 30 s) if it's 0,
  or poll `server/status` at that interval.
- **Permissions.** Each subcommand has a default member permission (Manage
  Server for moderation and settings, nothing for status and `/mc say`), and
  the LLM tools that change anything are `changes = true` and check the
  author's permissions as the command would.

---

## 6. Features

Rough cost: **S** a day or less once the module and connection exist, **M**
a few days, **L** a week or more. Ideas marked ⚠ need something beyond the
management protocol (§1).

### 6.1 Useful

| Feature | Uses | Cost |
|---|---|---|
| **`/mc status`**: online or not, version, who's on, for how long | `server/status`, joins/leaves | S |
| **A live status panel**: a pinned message that edits itself: up/down, players with their faces (from their UUIDs), uptime | heartbeat, joins/leaves, core panels | S |
| **Join/leave/up/down feed** in a channel, quietly batched so a flapping connection doesn't spam | notifications | S |
| **"Tell me when they're on"**: `/mc notify player` DMs you (or pings a role) when a given player joins. "Ping @minecraft when 3+ people are on." | `players/joined` | S |
| **Self-service allowlist**: `/mc join name` makes a request, admins approve with a button, LatiBot allowlists them and links the Discord and Minecraft accounts. Leaving the Discord server takes them off the allowlist (with an admin's OK). | `allowlist/add`, `/remove`, account table | M |
| **Moderation from Discord**: kick, ban with a reason and duration (`expires`), unban, ban list, with an audit log of who did what | `players/kick`, `bans/*` | S |
| **Settings and game rules panel**: difficulty, MOTD, view distance, max players; game rules listed with toggles and number fields | `serversettings/*`, `gamerules/*` | M |
| **Update and restart notices**: "going down for an update", a world-upgrade progress bar, "back up on 26.3.1". Driven by the notifications, so it works however the restart was started, `mc-weekly-restart`'s Sunday reboot included. | lifecycle + `world/*` | S |
| **`/mc save`** before a manual backup | `server/save` | S |
| **Presence**: "Playing Minecraft with 3 others" when anyone's on | `bot_status` capability | S. The status is global and `/status` sets it too, so it only applies when nobody set one by hand. |

### 6.2 Fun

| Feature | Uses | Cost |
|---|---|---|
| **Discord → game messages**: `/mc say text` shows up as `[Discord] name: text`; or a bridge channel where everything said is relayed. One way until lati-core sends chat (§6.4). | `system_message` | S |
| **Whisper to a player**: `/mc tell player text` to their action bar ("dinner's ready") | `system_message` with `receivingPlayers`, `overlay` | S |
| **DECtalk announcements**: when someone joins, LatiBot says it in the voice channel. "Steve has joined the Minecraft server." In DECtalk's voice. | `players/joined`, `speech` capability | S |
| **Voice → game**: when someone joins the Discord voice channel, players on the server see it on their action bar ("Alex is in voice"). | `system_message`, voice state events | S |
| **Playtime**: sessions recorded from joins and leaves; `/mc playtime`, a leaderboard, streaks, longest session, the server's busiest hours, peak-player records | joins/leaves, a table | M |
| **Weekly recap** from the `midnight` module's timer: hours played, who played most, who hasn't been on in a while | playtime | S after playtime |
| **The LLM knows the server**: tools `minecraft_status` ("who's on?"), `minecraft_message` ("tell Steve to come to dinner"), and admin-only `minecraft_set_difficulty`. Through the `model_tools` capability; the llm module needs no change. | `status`, `system_message`, settings | S–M |
| **Votes that change the game**: a Discord poll ("hard mode for an hour?", "keep inventory tonight?") applies itself when it closes, and puts the setting back when time's up | settings, `gamerules/update` | M |
| **Bedtime**: at midnight (the `midnight` module), everyone on the server gets "it's midnight. go to bed." on their action bar | `system_message` | S |

### 6.3 Funny

| Feature | Uses | Cost |
|---|---|---|
| **Fake advancements**: `/mc advancement player "Touch Grass"` puts *"Steve has made the advancement [Touch Grass]"* in chat, through the game's own translation key (`chat.type.advancement.task`), so it looks real. Fake challenge completions too. | `system_message` with `translatable` | S |
| **Fake deaths and fake joins**: *"Steve was struck by lightning"* (`death.attack.lightningBolt`), *"Herobrine joined the game"* (`multiplayer.player.joined`) | `system_message` with `translatable` | S |
| **The custom kick**: `/mc yeet player` kicks with a message of your choosing, or a fake-looking one ("You have been banned from this server. jk"). Rate-limited, opt-in role, and the player may come straight back. | `players/kick` with `message` | S |
| **Gamerule roulette / chaos button**: one random rule from a vetted list for 5 minutes, announced in game and in Discord, then put back. `random_tick_speed` 500, `fall_damage` off, `do_daylight_cycle` off on a full moon, `players_sleeping_percentage` 0, `do_mob_spawning` off. Survives a LatiBot restart (stored with its end time). | `gamerules/update`, `gamerules/updated` | M |
| **MOTD of the day**: the server-list message becomes the day's best Discord quote, the last trigger that fired, a line the LLM writes, or "last seen online: Steve, 3 days ago". | `motd/set` | S |
| **Heckling**: Discord members queue action-bar lines for a player ("we can see you", "that was a terrible build"). A cooldown per sender and per target. | `system_message` overlay | S |
| **The sad empty server**: nobody's been on for a week, and LatiBot posts about it, increasingly dramatically. | joins/leaves history | S |
| **Timeout**: a 60-second temporary ban (`expires`) for losing a Discord bet. Opt-in only. | `bans/add` with `expires` | S |

### 6.4 Beyond the vanilla protocol: lati-core methods ⚠

RCON is off on main, and it doesn't need turning on: lati-core can add these
as `laticore:` methods and notifications on the same socket (§2.2). Each is
a small piece of Java in a mod you already ship and update.

| lati-core adds | LatiBot does with it |
|---|---|
| `notification/chat` (player, text) | **Two-way chat bridge**: game chat into a Discord channel, Discord into the game (§6.2). With LatiBot's personas, each player's messages show up with their skin's face. |
| `notification/player/died` (player, death message) | Deaths in the feed. "Steve was blown up by Creeper (death #47)". A death leaderboard. |
| `notification/player/advancement` (player, advancement) | Real advancements in the feed |
| `server/restart` | **A Discord restart button that comes back**, through lati-core's `/latiserver` restart (exit 75, systemd starts it again). Fixes the `server/stop` gotcha of §2. Also lets LatiBot announce "restarting for a lati-core update". |
| `players/where` (player → dimension, position) | `/mc where player` with a link to BlueMap at that spot (map.example). BlueMap's own live-players JSON could do this today without a mod, for players BlueMap shows. |
| `server/tick` (MSPT, TPS) | Lag in `/mc status`, "the server is struggling" alerts. Or ask spark. |
| `world/info` (time, weather, day count) | "Day 1,204, raining, night in 3 minutes" in the status panel |
| `smite` (player), `weather/set`, `time/set` | **Funny, from Discord**: lightning on a player, thunderstorm on demand, "it is now midnight". Fixed, named actions, never a free-form command. |
| `message/styled` (a text component) | Coloured, clickable messages. The vanilla `system_message` takes only plain text or a translation key with string parameters. |

Log tailing (`latest.log`) could cover chat, deaths and advancements without
the mod, but it means parsing text and a way out of <minecraft-container>. The mod is
cleaner and already deployed.

---

## 7. Suggested order

0. On main: bind the management server to 192.0.2.54 with TLS (§2.1),
   and put the secret in LatiBot's `.env` on <bot-container>.
1. Module, config, the connection (IXWebSocket, JSON-RPC, reconnect),
   `rpc.discover`, `/mc status`, the feed, the status panel.
2. `/mc say` and `/mc tell`, the DECtalk join announcements, the LLM tools.
3. Moderation and the self-service allowlist with account linking.
4. Playtime and the weekly recap.
5. The funny ones: fake advancements, yeet, MOTD of the day, chaos button.
6. Settings and game-rule panel, votes.
7. lati-core methods (§6.4), starting with chat, deaths and restart, and
   LatiBot features for each one as it lands.

## 8. Decisions (2026-12-11)

1. **The management server is on the LAN, with TLS**: `wss://192.0.2.54:25585`,
   a self-signed certificate with main's IP in it, which LatiBot trusts alone.
   Only <bot-container> and loopback may reach it, and RCON (nftables in <minecraft-container>).
2. **Trusted servers only**: the Discord servers in LatiBot's `trusted_guilds`
   see Minecraft.
3. **Administrators only** for everything that changes the server, opping
   included (through `/mcadmin command`); linking never ops anybody.
4. **Linked accounts**: several Minecraft accounts per Discord user, each
   allowlisted automatically. Leaving Discord changes nothing.
5. **lati-core extends the protocol**: 0.6.0 adds restart, performance,
   world info, player details, styled messages, and chat, death,
   advancement and restart notifications (§6.4).
6. **Stop, start and restart from Discord, for admins**: stop through the
   protocol, start through an SSH forced command into <minecraft-container> (`mc-remote`),
   restart through lati-core, or the forced command without it.
7. **RCON on**, for `/mcadmin command`.
8. **The useful features first**; the fun and funny ones (§6.2, §6.3) are to
   be chosen afterwards.

What was built is [the minecraft module](../../src/modules/minecraft/README.md),
specified in [Minecraft.md](../../src/modules/minecraft/docs/Minecraft.md).
