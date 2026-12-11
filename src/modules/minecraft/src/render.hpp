#pragma once

#include "events.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::minecraft {

// What the module shows in Discord, and sends into the game
// (src/modules/minecraft/docs/Minecraft.md §3, §4). Pure, so the tests read
// exactly what people will.

/// "2h 5m", "12m", "40s".
[[nodiscard]] auto describe_duration(std::chrono::seconds length) -> std::string;

/// Someone on the server, and since when, when the bot saw them join.
struct online_player {
    player who;
    std::optional<std::chrono::sys_seconds> since;
};

/// lati-core's `server/performance`.
struct performance {
    double mspt = 0;
    double tps = 0;
    std::int64_t uptime_seconds = 0;
};

[[nodiscard]] auto parse_performance(const nlohmann::json& value) -> std::optional<performance>;

/// lati-core's `world/info`.
struct world_info {
    std::int64_t day = 0;
    int time_of_day = 0;
    bool raining = false;
    bool thundering = false;
};

[[nodiscard]] auto parse_world(const nlohmann::json& value) -> std::optional<world_info>;

/// Everything `/mc status` and the live status message show.
struct status_view {
    std::string name;
    bool connected = false;
    bool started = false;
    std::string version;
    std::vector<online_player> players;
    std::optional<performance> perf;
    std::optional<world_info> world;
    /// The unit's state from the control command, when the management
    /// server can't be reached and there is one.
    std::optional<std::string> unit_state;
};

[[nodiscard]] auto render_status(const status_view& view, std::chrono::sys_seconds now) -> std::string;

/// The emote called `name` as a Discord message shows it, from the bot's
/// copies; nothing when it has none.
using emote_lookup = std::function<std::optional<std::string>(std::string_view name)>;

/// Chat from the game for Discord: escaped, but with each `:name:` the bot
/// has an emote for shown as that emote (src/modules/minecraft/docs/Minecraft.md §4.1).
[[nodiscard]] auto render_chat_text(std::string_view text, const emote_lookup& emotes) -> std::string;

/// What the feed channel says about an event; nothing for one it keeps
/// quiet about. `session` is how long someone who left was on, when known;
/// `emotes` finds the emotes written in chat.
[[nodiscard]] auto render_feed(const server_event& event, std::string_view server, std::optional<std::chrono::seconds> session,
                               const emote_lookup& emotes = {}) -> std::optional<std::string>;

/// The feed's world-upgrade message, as it goes: under way at `progress`,
/// done, or failed with a reason.
[[nodiscard]] auto render_upgrade(std::string_view server, double progress) -> std::string;
[[nodiscard]] auto render_upgrade_done(std::string_view server) -> std::string;
[[nodiscard]] auto render_upgrade_failed(std::string_view server, std::string_view reason) -> std::string;

/// A Discord message for the game, as lati-core's styled message takes it:
/// "[Discord] name: text", the tag in Discord's blurple.
[[nodiscard]] auto bridge_component(std::string_view author, std::string_view text) -> nlohmann::json;

/// The same as plain text, for vanilla's system message.
[[nodiscard]] auto bridge_literal(std::string_view author, std::string_view text) -> std::string;

/// One server setting the admins may change from Discord
/// (src/modules/minecraft/docs/Minecraft.md §3.5).
struct setting_info {
    enum class kind : std::uint8_t { boolean, integer, text, difficulty, game_mode };

    std::string_view name;
    /// The name of `/set`'s one parameter.
    std::string_view param;
    kind type;
    std::string_view description;
};

[[nodiscard]] auto server_settings() -> std::span<const setting_info>;
[[nodiscard]] auto find_setting(std::string_view name) -> const setting_info*;

/// `typed` as the setting's value, or why it can't be.
[[nodiscard]] auto parse_setting_value(const setting_info& setting, std::string_view typed) -> std::expected<nlohmann::json, std::string>;

/// `typed` as a game rule's value, for a rule of `type` ("boolean" or
/// "integer"), or why it can't be.
[[nodiscard]] auto parse_gamerule_value(std::string_view type, std::string_view typed) -> std::expected<nlohmann::json, std::string>;

/// A value as Discord shows it: true and false as on and off.
[[nodiscard]] auto show_value(const nlohmann::json& value) -> std::string;

/// A ban, one line of `/mcadmin bans`.
[[nodiscard]] auto render_ban(const nlohmann::json& ban) -> std::string;

} // namespace latibot::minecraft
