#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::events {

/// How one link of a replacement is written, per server
/// (src/modules/links/docs/Url_Replacement.md §2.2).
///
/// `{url}` is the mirror link and appears exactly once. `{spoiler}` is `||`
/// on a link that was spoilered and nothing on one that was not, and appears
/// twice or not at all; without it, a spoilered link's whole line goes
/// between `||` and `||`. A replacement is one such line per link.
///
/// This is the format the bot has always used, and still uses until a server
/// picks another with `/links format`.
inline constexpr std::string_view default_replacement_format = "🔗 {spoiler}[_]({url}){spoiler}";

inline constexpr std::string_view url_placeholder = "{url}";
inline constexpr std::string_view spoiler_placeholder = "{spoiler}";

/// The longest format, in characters. Small enough that five links still fit
/// in a message, and that a format can be offered back as a slash command
/// choice, whose value Discord caps at 100.
inline constexpr std::size_t max_replacement_format_length = 100;

/// A format as somebody typed it, or why the bot cannot use it.
///
/// Refused: no `{url}` or more than one, `{spoiler}` other than twice or not
/// at all, any other `{name}`, more than one line, and anything that keeps
/// Discord from previewing the link (inside code, or between `<` and `>`) or
/// that a recompute could not read back (a link of its own, or text that runs
/// into the link). The format is trimmed.
[[nodiscard]] auto check_replacement_format(std::string_view text) -> std::optional<std::string>;

/// One link's line in `format`.
[[nodiscard]] auto render_replacement_line(std::string_view format, std::string_view url, bool spoilered) -> std::string;

/// The mirror links in `content`, in order, when every line of it is a line
/// in `format`; nothing when any is not. How the recompute recognises a
/// replacement in a format a server picked
/// (src/modules/linkstats/docs/Link_Stats.md §4.1).
[[nodiscard]] auto match_replacement_format(std::string_view format, std::string_view content) -> std::optional<std::vector<std::string>>;

/// Whether `format` has text of its own besides the link, spoiler bars and
/// spaces. Only then does a message in it say it was a replacement; one that
/// is only the link could be the bot posting any link at all, so the
/// recompute counts it only when it answered somebody's link.
[[nodiscard]] auto distinctive_format(std::string_view format) -> bool;

} // namespace latibot::events
