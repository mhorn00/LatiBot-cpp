#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace latibot::capabilities {

/// The bot's own copies of the custom emojis it has seen, by the names they
/// were given, for showing an emote written as `:name:` where Discord would
/// not, such as Minecraft's chat in its feed
/// (src/modules/minecraft/docs/Minecraft.md §4.1). Offered by the linkstats
/// module, which makes the copies; without it, no name is one.
class emoji_catalog {
public:
    virtual ~emoji_catalog() = default;

    emoji_catalog() = default;
    emoji_catalog(const emoji_catalog&) = delete;
    auto operator=(const emoji_catalog&) -> emoji_catalog& = delete;

    /// The emoji called `name` as a message shows it, `<:copy:id>` or
    /// `<a:copy:id>`, when the bot has a copy of one: matched against the
    /// original's name, so a copy renamed after a clash is still found.
    /// Nothing when there is none. A few indexed reads; safe from any thread.
    [[nodiscard]] virtual auto find(std::string_view name) const -> std::optional<std::string> = 0;
};

} // namespace latibot::capabilities
