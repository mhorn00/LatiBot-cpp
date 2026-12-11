#pragma once

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace latibot::minecraft {

// The management protocol's names (src/modules/minecraft/docs/Minecraft.md §5).
// Vanilla's are in every server since 1.21.9; lati-core's only where it is
// installed, which `rpc.discover` says.
namespace methods {

inline constexpr std::string_view discover = "rpc.discover";
inline constexpr std::string_view status = "minecraft:server/status";
inline constexpr std::string_view save = "minecraft:server/save";
inline constexpr std::string_view stop = "minecraft:server/stop";
inline constexpr std::string_view system_message = "minecraft:server/system_message";
inline constexpr std::string_view players = "minecraft:players";
inline constexpr std::string_view kick = "minecraft:players/kick";
inline constexpr std::string_view allowlist_add = "minecraft:allowlist/add";
inline constexpr std::string_view allowlist_remove = "minecraft:allowlist/remove";
inline constexpr std::string_view allowlist = "minecraft:allowlist";
inline constexpr std::string_view bans = "minecraft:bans";
inline constexpr std::string_view ban_add = "minecraft:bans/add";
inline constexpr std::string_view ban_remove = "minecraft:bans/remove";
inline constexpr std::string_view gamerules = "minecraft:gamerules";
inline constexpr std::string_view gamerule_update = "minecraft:gamerules/update";

/// `minecraft:serversettings/<name>`, and `/set` after it to change it.
inline constexpr std::string_view settings_prefix = "minecraft:serversettings/";

// lati-core's.
inline constexpr std::string_view restart = "lati-core:server/restart";
inline constexpr std::string_view performance = "lati-core:server/performance";
inline constexpr std::string_view world = "lati-core:world/info";
inline constexpr std::string_view player_details = "lati-core:players/details";
inline constexpr std::string_view styled_message = "lati-core:server/message";

} // namespace methods

/// A Minecraft account, as the protocol names one: its UUID, its name, or
/// both.
struct player {
    /// Hyphenated, lower case; empty when only the name is known.
    std::string id;
    std::string name;

    auto operator==(const player&) const -> bool = default;
};

/// A player from the protocol's `{id, name}`; nothing when it has neither.
[[nodiscard]] auto parse_player(const nlohmann::json& value) -> std::optional<player>;

/// A player as the protocol takes one: with whichever of id and name it has.
[[nodiscard]] auto to_json(const player& who) -> nlohmann::json;

/// What a server said happened, from a notification
/// (src/modules/minecraft/docs/Minecraft.md §5.2).
namespace server_events {

struct started {};
struct stopping {};
struct joined {
    player who;
};
struct left {
    player who;
};
struct upgrade_started {};
/// 0 to 1.
struct upgrade_progress {
    double done = 0;
};
struct upgrade_finished {};
struct upgrade_failed {
    std::string reason;
};
/// The server's state, sent as a heartbeat.
struct status {
    bool started = false;
    std::vector<player> players;
    std::string version;
};
struct gamerule_changed {
    std::string key;
    nlohmann::json value;
};

// lati-core's.
struct chat {
    player who;
    std::string text;
    /// `/me` rather than plain chat.
    bool emote = false;
};
struct died {
    player who;
    /// The death message, in English: "Steve was blown up by Creeper".
    std::string message;
};
struct advancement {
    player who;
    std::string title;
    std::string description;
    /// "task", "goal" or "challenge".
    std::string frame;
};
struct restart_scheduled {
    std::string reason;
    int delay_seconds = 0;
};

} // namespace server_events

using server_event = std::variant<server_events::started, server_events::stopping, server_events::joined, server_events::left,
                                  server_events::upgrade_started, server_events::upgrade_progress, server_events::upgrade_finished,
                                  server_events::upgrade_failed, server_events::status, server_events::gamerule_changed,
                                  server_events::chat, server_events::died, server_events::advancement, server_events::restart_scheduled>;

/// The event a notification reports; nothing for one this module doesn't
/// use, or that is missing what it needs.
[[nodiscard]] auto decode_notification(std::string_view method, const nlohmann::json& params) -> std::optional<server_event>;

/// A server state from `minecraft:server/status`'s result, or a heartbeat's.
[[nodiscard]] auto parse_status(const nlohmann::json& value) -> server_events::status;

/// One named parameter of a notification. The protocol sends params by
/// position, an array, but by name is read too.
[[nodiscard]] auto notification_param(const nlohmann::json& params, std::string_view name) -> const nlohmann::json*;

/// The method names a server offers, from `rpc.discover`'s result.
[[nodiscard]] auto discovered_methods(const nlohmann::json& schema) -> std::vector<std::string>;

/// Whether `name` could be a Java Edition account's name: 1 to 16 letters,
/// digits and underscores.
[[nodiscard]] auto valid_player_name(std::string_view name) -> bool;

} // namespace latibot::minecraft
