# Ideas

A suggestion box for LatiBot. Anybody in a server writes down something
they would like the bot to do with `/idea`. The admins read what was
suggested, say where each stands, and export the lot as a Markdown file to
work from.

Added 2026-12-08.

## 1. Why

Ideas for the bot came up in conversation and were lost there. Writing one
down should cost a single command, from anybody, and the admins should have
one place to go through them. That place is the bot itself, not a separate
document.

## 2. Behaviour

### 2.1 `/idea`

`/idea idea:<text>`, up to 1000 characters, for anybody: the command has no
default member permissions. The idea is stored with:

- the server;
- who suggested it, by id and by the name they showed then (their nickname
  here, else their display name, else their username);
- when it was suggested.

It starts out `open`. The reply is private and gives the idea's number.

Ideas belong to the server they were suggested in. Each server's admins see
their own.

### 2.2 `/ideas`

Manage Server by default, as Discord's integration settings can change. Every
reply is private.

| Subcommand | What it does |
|---|---|
| `list [status]` | Ten to a page, with ◀ / ▶. Shows open and planned ideas unless a status is picked (`open`, `planned`, `done`, `declined`, or `all`). Each line has the idea's number, its status when the list mixes them, the start of its first line, who suggested it, and when. A 📝 marks one with a note. The heading counts every status. |
| `show idea` | The whole idea, quoted; who suggested it and when; the note; and when it last changed. |
| `mark idea status [note]` | Sets where it stands. A note, when given, replaces the old one. |
| `edit idea [text] [note]` | Rewords it, or changes the note. `-` as the note clears it. |
| `remove idea` | Deletes it for good. Declining keeps it, so the same idea suggested again can be answered with why. |
| `export [status]` | The same ideas the list would show, as `ideas-<status>.md`: each idea with its number, status, text, who suggested it, the date, and the note. |

The statuses are:

- `open`: nobody has looked at it yet.
- `planned`: worth doing, not yet done.
- `done`.
- `declined`: looked at and not wanted.

`idea` options autocomplete. Numbers that start with what was typed come
first, then ideas whose text contains it, newest first. Typing the number by
hand, with or without `#`, works too.

### 2.3 Safety

- The list shows each idea as plain text: markdown escaped and `@` defused.
  A line cut short could otherwise end inside a code block, and an idea is
  somebody else's words.
- Every reply that mentions an author is sent with no allowed mentions, so
  showing who suggested something pings nobody.

## 3. Storage

One table, `ideas`, owned by the module and created by its own migration. Its
columns are:

- `id`
- `guild_id`
- `author_id` and `author_name`
- `text`
- `status`, stored as its name
- `note`, empty for none
- `created_at` and `updated_at`, in Unix seconds

Filters are applied in code, not SQL. A server has a few hundred ideas at
most, and one rule for what a filter shows beats keeping two in step.

## 4. Decisions

- **Two commands, not one with subcommands.** Discord sets default
  permissions per command. A separate `/ideas` lets Discord hide the admins'
  side from everybody else, and keeps `/idea` itself one option long.
- **Per server.** This matches every other module, and an admin of one
  server has no business reading another's suggestions.
- **No notification to the admins.** They go through the list when they
  choose to. A ping per idea would make suggesting something feel heavier
  than it should.
- **Export as Markdown.** It is the shape the ideas get used in, pasted into a
  planning session or a document. It reads fine as plain text too.
