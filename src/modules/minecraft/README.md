# The minecraft module

Connects the bot to a Minecraft server. Anybody in a trusted Discord server
can see who's on, link their Minecraft accounts (which puts them on the
allowlist), and get a DM when a friend joins. Its administrators can start,
stop and restart the server, run console commands, kick and ban, change
settings and game rules, and choose a channel for the server's feed: joins,
chat, deaths, advancements, and it going up and down. The feed channel can
be a two-way chat bridge.

It talks to the server through Minecraft's management protocol (1.21.9 and
later), RCON for console commands, and a configured command, an SSH forced
command on the homelab, that starts the server when it is off. lati-core,
when the server has it, adds chat, deaths, advancements, a warned restart,
and the server's performance. How it behaves, and why, is
[docs/Minecraft.md](docs/Minecraft.md); the commands' replies are in
[the user guide](../../../docs/User_Guide.md#minecraft).

Built unless `LATIBOT_WITH_MINECRAFT` is off. With no
`minecraft.management_url` in config.json it is idle, and its commands say
there's no server.

## What it owns

`tests/minecraft_module_test.cpp` checks the rows marked ✓ against what the
module registers, so this table cannot fall behind the code.

| What | | Checked |
|---|---|---|
| Commands | `/mc`, for anybody in a trusted server; `/mcadmin` (Administrator, and a trusted server's administrator or a trusted user) | ✓ |
| Panels | none | ✓ |
| Message stages | none | ✓ |
| Discord events | `minecraft: the chat bridge` (messages in a bridged feed channel go into the game), `minecraft: connecting to the server` (connecting) | ✓ |
| Timers | `the Minecraft call sweep`, every 5 seconds; `the Minecraft refresh`, every minute | ✓ |
| Tables | `minecraft_accounts`, `minecraft_watches` | ✓ |
| Model tools | none | |
| Per-server settings | `minecraft.feed_channel`, `minecraft.bridge`, `minecraft.status_message` | |
| Config section | `minecraft.name`, `minecraft.management_url`, `minecraft.management_certificate`, `minecraft.rcon_address`, `minecraft.control_command` | ✓ |
| Environment | `MINECRAFT_SECRET_<NAME>`, the management server's secret; `MINECRAFT_RCON_PASSWORD_<NAME>`, RCON's password | |
| Programs | the control command, usually ssh, for starting, stopping and restarting | |
| Permissions | none beyond sending messages | |
| Capabilities | offers none; uses emoji_catalog, when offered (linkstats): `:name:` in chat shows as the emote. Without it, it stays text. | |
| Requires | the core | |

## Files

| File | |
|---|---|
| `include/minecraft/module.hpp` | `make_module` and `config_defaults`, which the bot's module list calls |
| `src/module.cpp` | the module: its config, secrets, commands, timers, the bridge, and connecting |
| `src/minecraft_config.hpp` | its config section |
| `src/server.hpp`, `.cpp` | the server as the bot knows it, the feed, and what every command does |
| `src/minecraft_command.hpp`, `.cpp` | `/mc` and `/mcadmin` |
| `src/rpc.hpp`, `.cpp` | JSON-RPC 2.0 over a transport |
| `src/websocket_transport.hpp`, `.cpp` | the WebSocket to the management server, through ixwebsocket |
| `src/events.hpp`, `.cpp` | the protocol's method names, and notifications read as events |
| `src/render.hpp`, `.cpp` | the status, the feed's lines, the bridge's text, and the settings it may change |
| `src/rcon.hpp`, `.cpp` | RCON's packets, and running one console command |
| `src/control.hpp`, `.cpp` | the control command for start, stop, restart and status |
| `src/accounts.hpp`, `.cpp` | its tables: linked accounts and watches |
| `src/worker.hpp` | a thread for blocking work: RCON and the control command |
| `tests/` | `latibot_minecraft_tests`; `tests/fixtures/discover_26_3.json` is main's `rpc.discover`, from 2026-12-10 |
