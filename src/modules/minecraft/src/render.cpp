#include "render.hpp"

#include "core/util/text.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <type_traits>

namespace latibot::minecraft {
namespace {

/// The most of a Discord message the game gets: chat lines past this are
/// hard to read in game.
constexpr std::size_t bridge_limit = 256;

/// Discord's blurple, for the "[Discord]" tag.
constexpr std::string_view discord_colour = "#5865F2";

constexpr std::array<setting_info, 13> settings{{
    {.name = "difficulty", .param = "difficulty", .type = setting_info::kind::difficulty, .description = "peaceful, easy, normal or hard"},
    {.name = "motd", .param = "message", .type = setting_info::kind::text, .description = "the message in the server list"},
    {.name = "game_mode", .param = "mode", .type = setting_info::kind::game_mode, .description = "new players' game mode"},
    {.name = "force_game_mode",
     .param = "force",
     .type = setting_info::kind::boolean,
     .description = "everyone gets the game mode on joining"},
    {.name = "max_players", .param = "max", .type = setting_info::kind::integer, .description = "how many may be on at once"},
    {.name = "view_distance", .param = "distance", .type = setting_info::kind::integer, .description = "chunks sent to players"},
    {.name = "simulation_distance", .param = "distance", .type = setting_info::kind::integer, .description = "chunks that tick"},
    {.name = "pause_when_empty_seconds",
     .param = "seconds",
     .type = setting_info::kind::integer,
     .description = "pause after this long empty; 0 never"},
    {.name = "player_idle_timeout",
     .param = "seconds",
     .type = setting_info::kind::integer,
     .description = "kick after this long idle; 0 never"},
    {.name = "allow_flight", .param = "allow", .type = setting_info::kind::boolean, .description = "don't kick for flying"},
    {.name = "use_allowlist", .param = "use", .type = setting_info::kind::boolean, .description = "only the allowlist may join"},
    {.name = "enforce_allowlist",
     .param = "enforce",
     .type = setting_info::kind::boolean,
     .description = "kick those taken off the allowlist"},
    {.name = "spawn_protection_radius",
     .param = "radius",
     .type = setting_info::kind::integer,
     .description = "blocks around spawn only ops may change"},
}};

auto parse_bool(std::string_view typed) -> std::optional<bool> {
    const std::string lower = util::to_lower(util::trim(typed));
    if (lower == "true" || lower == "on" || lower == "yes" || lower == "1") return true;
    if (lower == "false" || lower == "off" || lower == "no" || lower == "0") return false;
    return std::nullopt;
}

auto parse_integer(std::string_view typed) -> std::optional<std::int64_t> {
    const std::string_view digits = util::trim(typed);
    std::int64_t value = 0;
    const auto [stop, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (error != std::errc{} || stop != digits.data() + digits.size() || digits.empty()) return std::nullopt;
    return value;
}

auto one_of(std::string_view typed, std::initializer_list<std::string_view> choices) -> std::expected<nlohmann::json, std::string> {
    const std::string lower = util::to_lower(util::trim(typed));
    for (const std::string_view each : choices) {
        if (lower == each) return nlohmann::json(std::string(each));
    }
    std::string listed;
    for (const std::string_view each : choices) {
        if (!listed.empty()) listed += ", ";
        listed += each;
    }
    return std::unexpected(std::format("it's one of {}", listed));
}

/// Where the sun is, from the time of day in ticks (0 is sunrise).
auto time_of_day(int ticks) -> std::string_view {
    if (ticks < 6000) return "morning";
    if (ticks < 12000) return "afternoon";
    if (ticks < 13000) return "evening";
    if (ticks < 23000) return "night";
    return "dawn";
}

/// A name from the game, safe in a message.
auto shown(const player& who) -> std::string {
    return util::plain_text(who.name.empty() ? who.id : who.name);
}

auto progress_bar(double done) -> std::string {
    constexpr int segments = 10;
    const int filled = std::clamp(static_cast<int>(std::lround(done * segments)), 0, segments);
    std::string bar;
    for (int at = 0; at < segments; ++at) {
        bar += at < filled ? "▰" : "▱";
    }
    return bar;
}

} // namespace

auto describe_duration(std::chrono::seconds length) -> std::string {
    const auto total = std::max<std::int64_t>(length.count(), 0);
    const std::int64_t days = total / 86400;
    const std::int64_t hours = (total % 86400) / 3600;
    const std::int64_t minutes = (total % 3600) / 60;
    if (days > 0) return std::format("{}d {}h", days, hours);
    if (hours > 0) return std::format("{}h {}m", hours, minutes);
    if (minutes > 0) return std::format("{}m", minutes);
    return std::format("{}s", total);
}

auto parse_performance(const nlohmann::json& value) -> std::optional<performance> {
    if (!value.is_object() || !value.contains("mspt")) return std::nullopt;
    return performance{
        .mspt = value.value("mspt", 0.0), .tps = value.value("tps", 0.0), .uptime_seconds = value.value("uptime_seconds", 0)};
}

auto parse_world(const nlohmann::json& value) -> std::optional<world_info> {
    if (!value.is_object() || !value.contains("time_of_day")) return std::nullopt;
    return world_info{.day = value.value("day", std::int64_t{0}),
                      .time_of_day = value.value("time_of_day", 0),
                      .raining = value.value("raining", false),
                      .thundering = value.value("thundering", false)};
}

auto render_status(const status_view& view, std::chrono::sys_seconds now) -> std::string {
    const std::string name = std::format("**{}**", util::plain_text(view.name));
    if (!view.connected) {
        if (view.unit_state == "inactive" || view.unit_state == "failed")
            return std::format("🔴 {} is stopped ({})", name, *view.unit_state);
        if (view.unit_state == "activating" || view.unit_state == "active") {
            return std::format("🟡 {} is starting up (or its management server is down)", name);
        }
        return std::format("⚪ i can't reach {} right now", name);
    }
    if (!view.started) return std::format("🟡 {} is starting up", name);

    std::string out = std::format("🟢 {} is up", name);
    if (!view.version.empty()) out += std::format(" · {}", util::plain_text(view.version));
    out += "\n";

    if (view.players.empty()) {
        out += "nobody's on\n";
    } else {
        std::string listed;
        for (const online_player& each : view.players) {
            if (!listed.empty()) listed += ", ";
            listed += shown(each.who);
            if (each.since) listed += std::format(" ({})", describe_duration(now - *each.since));
        }
        out += std::format("**{} on:** {}\n", view.players.size(), listed);
    }

    if (view.perf) {
        out += std::format("-# {:.1f} TPS · {:.1f} ms a tick · up {}\n", view.perf->tps, view.perf->mspt,
                           describe_duration(std::chrono::seconds(view.perf->uptime_seconds)));
    }
    if (view.world) {
        std::string weather = view.world->thundering ? " · thunderstorm" : view.world->raining ? " · raining" : "";
        out += std::format("-# day {} · {}{}\n", view.world->day, time_of_day(view.world->time_of_day), weather);
    }
    if (out.ends_with('\n')) out.pop_back();
    return out;
}

auto render_chat_text(std::string_view text, const emote_lookup& emotes) -> std::string {
    if (!emotes) return util::plain_text(text);

    // Discord's own rule for an emoji's name: 2 to 32 letters, digits and
    // underscores.
    const auto emote_name = [](std::string_view name) {
        return name.size() >= 2 && name.size() <= 32 &&
               std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
    };

    std::string out;
    std::size_t plain_from = 0;
    std::size_t search = 0;
    while (true) {
        const auto open = text.find(':', search);
        if (open == std::string_view::npos) break;
        const auto close = text.find(':', open + 1);
        if (close == std::string_view::npos) break;
        const auto name = text.substr(open + 1, close - open - 1);
        std::optional<std::string> emote;
        if (emote_name(name)) emote = emotes(name);
        if (emote) {
            out += util::plain_text(text.substr(plain_from, open - plain_from));
            out += *emote;
            plain_from = close + 1;
            search = close + 1;
        } else {
            // The closing colon may open the next one: "12:30 :wave:".
            search = close;
        }
    }
    out += util::plain_text(text.substr(plain_from));
    return out;
}

auto render_feed(const server_event& event, std::string_view server, std::optional<std::chrono::seconds> session,
                 const emote_lookup& emotes) -> std::optional<std::string> {
    const std::string name = util::plain_text(server);
    return std::visit(
        [&](const auto& happened) -> std::optional<std::string> {
            using namespace server_events;
            using type = std::decay_t<decltype(happened)>;
            if constexpr (std::is_same_v<type, started>) {
                return std::format("🟢 **{}** is up", name);
            } else if constexpr (std::is_same_v<type, stopping>) {
                return std::format("🔴 **{}** is stopping", name);
            } else if constexpr (std::is_same_v<type, joined>) {
                return std::format("**{}** joined the game", shown(happened.who));
            } else if constexpr (std::is_same_v<type, left>) {
                if (session) return std::format("**{}** left the game (on for {})", shown(happened.who), describe_duration(*session));
                return std::format("**{}** left the game", shown(happened.who));
            } else if constexpr (std::is_same_v<type, chat>) {
                if (happened.text.empty()) return std::nullopt;
                if (happened.emote) return std::format("\\* **{}** {}", shown(happened.who), render_chat_text(happened.text, emotes));
                return std::format("**<{}>** {}", shown(happened.who), render_chat_text(happened.text, emotes));
            } else if constexpr (std::is_same_v<type, died>) {
                const std::string message = happened.message.empty() ? shown(happened.who) + " died" : util::plain_text(happened.message);
                return std::format("💀 {}", message);
            } else if constexpr (std::is_same_v<type, advancement>) {
                std::string_view made = "has made the advancement";
                if (happened.frame == "goal") made = "has reached the goal";
                if (happened.frame == "challenge") made = "has completed the challenge";
                std::string out = std::format("🏆 **{}** {} **[{}]**", shown(happened.who), made, util::plain_text(happened.title));
                if (!happened.description.empty()) out += std::format("\n-# {}", util::plain_text(happened.description));
                return out;
            } else if constexpr (std::is_same_v<type, restart_scheduled>) {
                std::string out = std::format("🔄 **{}** restarts", name);
                out += happened.delay_seconds > 0 ? std::format(" in {}", describe_duration(std::chrono::seconds(happened.delay_seconds)))
                                                  : std::string(" now");
                if (!happened.reason.empty()) out += std::format(": {}", util::plain_text(happened.reason));
                return out;
            } else {
                return std::nullopt;
            }
        },
        event);
}

auto render_upgrade(std::string_view server, double progress) -> std::string {
    return std::format("🛠️ **{}** is upgrading its world: {} {}%", util::plain_text(server), progress_bar(progress),
                       static_cast<int>(std::lround(std::clamp(progress, 0.0, 1.0) * 100)));
}

auto render_upgrade_done(std::string_view server) -> std::string {
    return std::format("🛠️ **{}** upgraded its world: {} 100%", util::plain_text(server), progress_bar(1.0));
}

auto render_upgrade_failed(std::string_view server, std::string_view reason) -> std::string {
    if (reason.empty()) return std::format("⚠️ **{}** couldn't upgrade its world", util::plain_text(server));
    return std::format("⚠️ **{}** couldn't upgrade its world: {}", util::plain_text(server), util::plain_text(reason));
}

auto bridge_component(std::string_view author, std::string_view text) -> nlohmann::json {
    std::string flat(text);
    std::ranges::replace(flat, '\n', ' ');
    return nlohmann::json::array({
        {{"text", "[Discord] "}, {"color", discord_colour}},
        {{"text", std::format("{}: ", author)}, {"color", "white"}},
        {{"text", util::truncate(util::trim(flat), bridge_limit)}, {"color", "white"}},
    });
}

auto bridge_literal(std::string_view author, std::string_view text) -> std::string {
    std::string flat(text);
    std::ranges::replace(flat, '\n', ' ');
    return std::format("[Discord] {}: {}", author, util::truncate(util::trim(flat), bridge_limit));
}

auto server_settings() -> std::span<const setting_info> {
    return settings;
}

auto find_setting(std::string_view name) -> const setting_info* {
    const auto found = std::ranges::find(settings, util::to_lower(util::trim(name)), &setting_info::name);
    return found == settings.end() ? nullptr : &*found;
}

auto parse_setting_value(const setting_info& setting, std::string_view typed) -> std::expected<nlohmann::json, std::string> {
    switch (setting.type) {
    case setting_info::kind::boolean:
        if (const auto value = parse_bool(typed)) return nlohmann::json(*value);
        return std::unexpected(std::string("it's on or off"));
    case setting_info::kind::integer:
        if (const auto value = parse_integer(typed); value && *value >= 0) return nlohmann::json(*value);
        return std::unexpected(std::string("it's a whole number, 0 or more"));
    case setting_info::kind::text:
        return nlohmann::json(std::string(util::trim(typed)));
    case setting_info::kind::difficulty:
        return one_of(typed, {"peaceful", "easy", "normal", "hard"});
    case setting_info::kind::game_mode:
        return one_of(typed, {"survival", "creative", "adventure", "spectator"});
    }
    return std::unexpected(std::string("i don't know that kind of setting"));
}

auto parse_gamerule_value(std::string_view type, std::string_view typed) -> std::expected<nlohmann::json, std::string> {
    if (type == "boolean") {
        if (const auto value = parse_bool(typed)) return nlohmann::json(*value);
        return std::unexpected(std::string("that rule is true or false"));
    }
    if (const auto value = parse_integer(typed)) return nlohmann::json(*value);
    return std::unexpected(std::string("that rule is a whole number"));
}

auto show_value(const nlohmann::json& value) -> std::string {
    if (value.is_boolean()) return value.get<bool>() ? "on" : "off";
    if (value.is_string()) return value.get<std::string>();
    return value.dump();
}

auto render_ban(const nlohmann::json& ban) -> std::string {
    const auto who = parse_player(ban.value("player", nlohmann::json()));
    std::string line = std::format("**{}**", who ? shown(*who) : std::string("someone"));
    if (const std::string reason = ban.value("reason", std::string()); !reason.empty()) line += " — " + util::plain_text(reason);
    if (const std::string expires = ban.value("expires", std::string()); !expires.empty()) {
        line += std::format(" · until {}", util::plain_text(expires.substr(0, 16)));
    }
    if (const std::string source = ban.value("source", std::string()); !source.empty())
        line += std::format(" · by {}", util::plain_text(source));
    return line;
}

} // namespace latibot::minecraft
