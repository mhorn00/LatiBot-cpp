# Image generation

`/imagine` makes an image from a prompt with a model the owner offers, on the
owner's own ComfyUI. The laptop does the work and the deciding (which models,
what a prompt may say), and the bot asks, follows and posts. The laptop's side
is the owner's image-gen project, whose README has the same contract under
"Discord bot (/t2i/bot)".

What was decided, and by whom, is in the planning of 2026-12-12 between the
bot's session and the laptop's: the bot enforces everything about people
(who may, how often), and the laptop everything about images (which models,
the SFW filter, the output check, its own queue).

## 1. Where things run

| | Where |
|---|---|
| ComfyUI and the bot's API | the owner's laptop, port 8188, on the home network only, never public |
| The bot | its own host on the same network |
| The GPU switch | `bot_gpu.ps1` on the laptop, reached by SSH with a forced command |

The addresses, accounts and paths of the real setup are in private notes
outside the repo (`private/`, which git ignores).

The laptop's GPU serves either the LLM gateway or ComfyUI. When the gateway has
it, ComfyUI is stopped and its API is down with it: the bot says image gen is
offline, and an admin can turn it on from Discord (§7).

## 2. The commands

### 2.1 `/imagine prompt [model] [shape] [seed] [nsfw]`

For anybody, in a server where an admin ran `/imagegen enable`.

- **prompt**: up to 1500 characters, sent as written. The laptop filters it,
  best effort SFW, and may take words out or add a character LoRA's trigger
  tags. Discord is only ever shown the prompt as the person wrote it, with
  "the filter adjusted this prompt" when the filter took something out; what
  was taken out is never shown, so nobody can probe the filter's list.
- **model**: one the laptop lists (`GET /models`), offered as autocomplete and
  cached for five minutes. The first in the list when not given.
- **shape**: square, portrait, landscape or wide; square when not given. A
  shape the model doesn't make is refused before anything is sent.
- **seed**: a whole number up to 2⁶⁴−1, sent as a string; random otherwise.
- **nsfw**: NSFW mode (§2.4); off when not given.

Refused privately, before anything is sent: image gen isn't set up or is off
here, they are blocked, the prompt or seed is bad, the model or shape is
unknown, or they are at a cap (§2.3). Otherwise the reply is public: "thinking…",
then the progress with a Cancel button, then the image.

### 2.2 `/gallery [user]`

The images made in this server, newest first, ten a page, from the bot's own
records: number, the start of the prompt as written, the model, who, when,
and a link to the message it is in. Private to whoever asked. NSFW images,
marked 🔞, are listed only in an age-restricted channel.

### 2.3 `/imagegen` (Manage Server)

| Subcommand | |
|---|---|
| `enable`, `disable` | `/imagine` here, off until enabled |
| `status` | on or off here, whether the laptop answers, its queue, its models, and the GPU |
| `blacklist add user`, `blacklist remove user`, `blacklist list` | who may not use `/imagine` here |
| `caps set [user] [per_minute] [per_hour] [per_day] [at_once]` | limits for everyone here, or one person; 0 is no limit, and what isn't given is left as it was |
| `caps show [user]`, `caps clear [user]` | the limits in effect; back to the server's, or the defaults |
| `nsfw server off\|everyone\|listed` | who may ask for NSFW images here (§2.4); off until set |
| `nsfw user user allow\|deny\|reset` | one person allowed or denied, or back to the server's setting |
| `nsfw show` | the setting here, and who is allowed or denied |
| `gpu on [hours]`, `gpu off`, `gpu status` | the GPU switch (§7); the bot's `trusted_users` only, whatever their server permissions |

The default caps are ten an hour and two being made at once, per person per
server. A person's own caps win over the server's, which win over the
defaults. What counts against a cap: an image made or released, and a
blocked prompt, so the filter can't be probed for free. What doesn't: a held
image, and a failure the laptop caused (cancelled, out of memory, ComfyUI
restarted, timed out, lost).

### 2.4 NSFW mode

`/imagine nsfw:true` asks the laptop for NSFW mode, where its filter takes
nothing out and refuses only anything to do with minors. The bot sends it
only when all of these hold, and refuses privately otherwise:

1. the channel is age-restricted, or is a thread in one: Discord allows
   adult content nowhere else, spoilered or not;
2. the server's setting (`/imagegen nsfw server`, `imagegen_nsfw` in
   `guild_settings`) is `everyone`, or `listed` and the person was allowed;
3. the person isn't denied (`imagegen_nsfw_users`): a denial always wins.

Whether NSFW mode is on at all, and for which models, is the laptop owner's
switch: the laptop answers 403 nsfw_disabled, and the bot says what it said.

NSFW images are posted as spoilers (`SPOILER_image-N.png`): in the reply,
in the channel, and when released. They count and refund like any other.

An NSFW image the output check holds may show a minor. It is never fetched
by the bot or sent over Discord: the trusted users' DM says it was held, with
only a Discard button, and Release is refused. It can be released only on the
laptop's own page, after a person has looked at it there; the held check then
posts it, spoilered. The laptop enforces the same (403 release_on_laptop).

## 3. An image's life

1. `/imagine` checks everything it can without the laptop, then writes the job
   down in `imagegen_jobs` under the cap check, in one lock, so two at once
   can't both slip under a cap. It defers, publicly.
2. `POST /generate`. A refusal answers the reply and forgets the job, except
   a blocked prompt, which stays and counts. Nothing answering is "offline":
   the reply offers an "Ask an admin to turn it on" button, at most once a
   half hour per person and per server, which DMs the trusted users a "Turn it
   on for N h" button.
3. The job is followed: `GET /jobs/{id}` every `poll_seconds`, the reply
   edited only when what it says changes. While the laptop doesn't answer,
   the wait doubles up to a minute; after a day of that, or a 404, the job is
   lost.
4. Done: the image is fetched as PNG, or WebP when the PNG is over Discord's
   10 MB, and shown in the reply. An interaction's token lasts 15 minutes, so
   after 14 the reply says the image will be posted in the channel, and it is:
   a message answering the reply, which pings whoever asked.
5. Failed: the reply says why, in words of the bot's own.
6. Held by the output check: the slot is given back, the reply says so, and
   each trusted user gets a DM with the image as a spoiler and Release and
   Discard buttons. The first to answer decides, and every admin's DM then
   says who did what. The held check asks after every held job for seven
   days, so one released from the laptop's gallery is posted too.

After a restart, every job the laptop has and hadn't finished is followed
again, and ends in the channel. One that never reached the laptop is let go.

Cancel is for whoever asked, or anybody who can manage the server. A queued
job leaves the queue; a running one stops when ComfyUI can, or its image is
thrown away.

## 4. The laptop's API, version 1

`http://<laptop>:8188/t2i/bot/api`, every call with `Authorization: Bearer
<COMFY_BOT_TOKEN>`. Discord ids and seeds are strings everywhere.

| Call | Answer |
|---|---|
| `GET /health` | `{ok, queue_len, bot_jobs_pending, api_version}`; the queue counts bot jobs only |
| `GET /models` | `[{id, label, description, shapes}]`; ids are fixed slugs |
| `POST /generate {model, prompt, shape, seed?, mode:"sfw", requester:{user_id, user_name, guild_id, channel_id}}` | 202 `{job_id, state, queue_position, final_prompt, removed}` |
| `GET /jobs/{id}` | `{state, queue_position, progress, image_id, seed, final_prompt, removed, loras_added, error, message}` |
| `POST /jobs/{id}/cancel`, `/release`, `/discard` | 2xx when taken |
| `GET /jobs/{id}/image` | a held image, for the admins' DM |
| `GET /images/{id}?format=png` or `webp` | the image's bytes |

States: filtering, queued, running, then done, failed or held; held becomes
released or discarded. A state the bot doesn't know is read as still being
made. Progress is 0 to 1, null while the model loads.

Errors are `{error, message}`: 401 unauthorized; 400 bad_request, with
`supported_shapes` for a shape; 404 unknown_model, or not_found for a job; 403
nsfw_disabled; 422 blocked_prompt; 429 busy with `retry_after_s`. A failed
job's `error` is oom, comfy_error, cancelled, restarted, timeout or
blocked_prompt. Nothing answering at all means ComfyUI is off.

The laptop keeps jobs for seven days, across its restarts, and puts bot jobs
at the front of its queue; `queue_position` counts only bot jobs ahead, so
nobody can tell when the owner is generating.

`tests/fixtures/bot_api_examples.json` is the laptop's own answers, which the
tests read.

## 5. Configuration

`imagegen` in config.json:

| Key | |
|---|---|
| `url` | `http://<laptop>:8188`. Empty: idle. |
| `poll_seconds` | How often a job is asked about, 1 to 30; 2. |
| `gpu_command` | e.g. `/usr/bin/ssh -i <key> -o BatchMode=yes -o StrictHostKeyChecking=yes -o UserKnownHostsFile=<known_hosts> <user>@<laptop> {action}`. Empty: no `/imagegen gpu`. |
| `gpu_hours` | How long `gpu on` and the admins' "Turn it on" button last, 1 to 8; 1. |

`COMFY_BOT_TOKEN`, in `.env` or the environment, is the token the laptop's
`/t2i/bot` page makes. It is masked in the log channel.

## 6. Tables

- `imagegen_jobs`: every image asked for, with the prompt as written and as
  made, the LoRAs the laptop added, the state, whether it counts against the
  caps, and the reply it shows on. The caps are counted from here, so they
  survive a restart. `mode` is sfw or nsfw.
- `imagegen_held_notes`: the DMs about each held image.
- `imagegen_blocked`: the blacklist, per server.
- `imagegen_caps`: per server (user 0) and per person; NULL leaves a window to
  the level above, 0 is no limit.
- `imagegen_nsfw_users`: the people a server allowed (1) or denied (0) NSFW
  images one by one.

## 7. The GPU switch

`gpu_command` is a program and its arguments, split on spaces and never given
to a shell, with `{action}` replaced by `status`, `on <hours>` or `off`. In the
deployment it is SSH into the laptop with a key of its own, which the laptop's
`authorized_keys` restricts to `bot_gpu.ps1`, from the bot's address only. The script
reads `SSH_ORIGINAL_COMMAND` and accepts only those three. It runs on a thread
of its own for up to three minutes: turning image mode on waits for the
gateway to stop and ComfyUI to start.

On success it prints one JSON line, `{mode, until, comfy, queue, by}`: mode
`image` or `normal`, until when image mode lasts, ComfyUI `running` or
`stopped`, and who turned it on, `bot` or `owner`.

| Exit | |
|---|---|
| 0 | done, and the status line |
| 1 | the switch failed |
| 2 | not one of the three commands |
| 3 | `off` while images are being made |
| 4 | `off` while the owner's own window is open: Discord can't end it |
| 255 | ssh's own: it couldn't connect, or the host key didn't match |

`on` while image mode is already on changes nothing: the switch restarts
ComfyUI, which would end the jobs in it, so a window is never lengthened.
