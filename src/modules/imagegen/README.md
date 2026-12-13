# The imagegen module

Makes images with `/imagine`, through the owner's ComfyUI on their laptop. The
laptop holds the models, filters every prompt, makes the image and keeps it in
a gallery of the bot's own; the bot asks for the image, follows it while it is
made, and posts it. Admins turn it on per server, block people and set limits
with `/imagegen`. How it behaves, and why, is
[docs/Image_Generation.md](docs/Image_Generation.md); the commands' replies are
in [the user guide](../../../docs/User_Guide.md#image-generation).

Built unless `LATIBOT_WITH_IMAGEGEN` is off. Without `imagegen.url` and
`COMFY_BOT_TOKEN` it is idle, and `/imagine` says image gen isn't set up.

## What it owns

`tests/imagegen_module_test.cpp` checks the rows marked ✓ against what the
module registers, so this table cannot fall behind the code.

| What | | Checked |
|---|---|---|
| Commands | `/imagine` and `/gallery`, for anybody; `/imagegen` (Manage Server) | ✓ |
| Panels | `imgcancel`, `imgrelease`, `imgdiscard`, `imgask`, `imgenable`, `imggallery` | ✓ |
| Message stages | none | ✓ |
| Discord events | none | ✓ |
| Timers | `the held image check`, every minute; `following images again`, once, 15 seconds after starting | ✓ |
| Tables | `imagegen_jobs`, `imagegen_held_notes`, `imagegen_blocked`, `imagegen_caps`, `imagegen_nsfw_users` | ✓ |
| Model tools | none | |
| Per-server settings | imagegen_enabled, off until `/imagegen enable`; imagegen_nsfw, off, everyone or listed, off until `/imagegen nsfw server` | |
| Config section | `imagegen.url`, `imagegen.poll_seconds`, `imagegen.gpu_command`, `imagegen.gpu_hours` | ✓ |
| Environment | COMFY_BOT_TOKEN, the laptop's bearer token | |
| Programs | ssh, through gpu_command, for `/imagegen gpu` | |
| Permissions | Send Messages and Attach Files, for images that finish late or that an admin released; warned about per server when missing | |
| Capabilities | offers none, uses none | |
| Requires | the core | |

## Files

| File | |
|---|---|
| `include/imagegen/module.hpp` | `make_module` and `config_defaults`, which the bot's module list calls |
| `src/module.cpp` | the module: its config, token, commands, buttons and timers |
| `src/imagegen_config.hpp` | its config section |
| `src/api.hpp`, `.cpp` | the laptop's API, version 1: its answers read, and the calls |
| `src/store.hpp`, `.cpp` | its tables: jobs, the admins' notes on held images, the blacklist, the caps, and who may ask for NSFW images |
| `src/service.hpp`, `.cpp` | an image from /imagine to the channel: sending, following, held images, the GPU switch |
| `src/gpu.hpp`, `.cpp` | the GPU switch's status line and exit codes |
| `src/render.hpp`, `.cpp` | what it says: progress, results, refusals, the gallery, the admins' notes |
| `src/commands.hpp`, `.cpp` | `/imagine`, `/gallery`, `/imagegen`, and every button |
| `tests/` | `latibot_imagegen_tests`; `tests/fixtures/bot_api_examples.json` is the laptop's own answers, from 2026-12-12 |
