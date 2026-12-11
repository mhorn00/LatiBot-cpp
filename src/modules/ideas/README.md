# The ideas module

A suggestion box for the bot itself: anybody writes an idea down with
`/idea`, and the server's admins read, sort and export them with `/ideas`.
How it behaves, and why, is [docs/Ideas.md](docs/Ideas.md); the commands'
replies are in [the user guide](../../../docs/User_Guide.md#ideas).

Built unless `LATIBOT_WITH_IDEAS` is off. Leaving it out leaves its table and
its rows where they are, for when it is built again.

## What it owns

`tests/ideas_module_test.cpp` checks the rows marked ✓ against what the
module registers, so this table cannot fall behind the code.

| What | | Checked |
|---|---|---|
| Commands | `/idea`, for anybody; `/ideas` (Manage Server) | ✓ |
| Panels | `ideas` (the list's pages) | ✓ |
| Message stages | none | ✓ |
| Discord events | none | ✓ |
| Timers | none | ✓ |
| Tables | `ideas` | ✓ |
| Model tools | none | |
| Per-server settings | none | |
| Config section | none | ✓ |
| Environment | none | |
| Capabilities | offers none, uses none | |
| Requires | the core | |

## Files

| File | |
|---|---|
| `include/ideas/module.hpp` | `make_module`, which the bot's module list calls |
| `src/module.cpp` | the module: its schema, commands and panel |
| `src/ideas.hpp`, `.cpp` | an idea, its statuses, the list filters, and the store |
| `src/idea_command.hpp`, `.cpp` | `/idea`, `/ideas`, the list's pages and the export |
| `tests/` | `latibot_ideas_tests` |
