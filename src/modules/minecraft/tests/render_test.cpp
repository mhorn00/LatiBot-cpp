// What the module shows in Discord and sends into the game
// (src/modules/minecraft/docs/Minecraft.md §3, §4).

#include "render.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

using namespace latibot::minecraft;
using namespace std::chrono_literals;

namespace {

const auto noon = std::chrono::sys_seconds(std::chrono::seconds{1'765'454'400});

auto online(std::string_view name, std::optional<std::chrono::seconds> on_for = std::nullopt) -> online_player {
    return {.who = {.id = {}, .name = std::string(name)}, .since = on_for ? std::optional(noon - *on_for) : std::nullopt};
}

auto up(std::vector<online_player> players) -> status_view {
    return {.name = "main",
            .connected = true,
            .started = true,
            .version = "26.3",
            .players = std::move(players),
            .perf = std::nullopt,
            .world = std::nullopt,
            .unit_state = std::nullopt};
}

} // namespace

TEST_CASE("durations read as the largest two units", "[minecraft]") {
    CHECK(describe_duration(40s) == "40s");
    CHECK(describe_duration(12min) == "12m");
    CHECK(describe_duration(2h + 5min + 3s) == "2h 5m");
    CHECK(describe_duration(50h) == "2d 2h");
    CHECK(describe_duration(-5s) == "0s");
}

TEST_CASE("the status says who's on and for how long", "[minecraft]") {
    CHECK(render_status(up({}), noon) == "🟢 **main** is up · 26.3\nnobody's on");
    CHECK(render_status(up({online("Alex", 12min), online("Steve")}), noon) == "🟢 **main** is up · 26.3\n**2 on:** Alex (12m), Steve");
}

TEST_CASE("with lati-core, the status adds performance and the world", "[minecraft]") {
    status_view view = up({});
    view.perf = performance{.mspt = 12.34, .tps = 20.0, .uptime_seconds = 3 * 86400 + 4 * 3600};
    view.world = world_info{.day = 1204, .time_of_day = 18000, .raining = true, .thundering = false};
    CHECK(render_status(view, noon) ==
          "🟢 **main** is up · 26.3\nnobody's on\n-# 20.0 TPS · 12.3 ms a tick · up 3d 4h\n-# day 1204 · night · raining");
}

TEST_CASE("a server that's down says how, as far as the bot can tell", "[minecraft]") {
    status_view view{.name = "main",
                     .connected = false,
                     .started = false,
                     .version = {},
                     .players = {},
                     .perf = std::nullopt,
                     .world = std::nullopt,
                     .unit_state = std::nullopt};
    CHECK(render_status(view, noon) == "⚪ i can't reach **main** right now");
    view.unit_state = "inactive";
    CHECK(render_status(view, noon) == "🔴 **main** is stopped (inactive)");
    view.unit_state = "activating";
    CHECK(render_status(view, noon).starts_with("🟡 **main** is starting up"));
    view.connected = true;
    CHECK(render_status(view, noon) == "🟡 **main** is starting up");
}

TEST_CASE("the feed's lines, in the game's own words where it has them", "[minecraft]") {
    const player steve{.id = {}, .name = "Steve"};
    CHECK(render_feed(server_events::started{}, "main", std::nullopt) == "🟢 **main** is up");
    CHECK(render_feed(server_events::stopping{}, "main", std::nullopt) == "🔴 **main** is stopping");
    CHECK(render_feed(server_events::joined{steve}, "main", std::nullopt) == "**Steve** joined the game");
    CHECK(render_feed(server_events::left{steve}, "main", 65min) == "**Steve** left the game (on for 1h 5m)");
    CHECK(render_feed(server_events::chat{.who = steve, .text = "hi", .emote = false}, "main", std::nullopt) == "**<Steve>** hi");
    CHECK(render_feed(server_events::chat{.who = steve, .text = "waves", .emote = true}, "main", std::nullopt) == "\\* **Steve** waves");
    CHECK(render_feed(server_events::died{.who = steve, .message = "Steve was blown up by Creeper"}, "main", std::nullopt) ==
          "💀 Steve was blown up by Creeper");
    CHECK(render_feed(server_events::advancement{.who = steve, .title = "Diamonds!", .description = "Acquire diamonds", .frame = "task"},
                      "main", std::nullopt) == "🏆 **Steve** has made the advancement **[Diamonds!]**\n-# Acquire diamonds");
    CHECK(render_feed(server_events::advancement{.who = steve, .title = "Free the End", .description = {}, .frame = "goal"}, "main",
                      std::nullopt) == "🏆 **Steve** has reached the goal **[Free the End]**");
    CHECK(render_feed(server_events::restart_scheduled{.reason = "updating lati-core", .delay_seconds = 30}, "main", std::nullopt) ==
          "🔄 **main** restarts in 30s: updating lati-core");
    // Quiet about the heartbeat.
    CHECK_FALSE(render_feed(server_events::status{}, "main", std::nullopt).has_value());
}

TEST_CASE("what players write can't ping anyone or break the formatting", "[minecraft]") {
    const auto line = render_feed(server_events::chat{.who = {.id = {}, .name = "x_y_"}, .text = "@everyone **bold**", .emote = false},
                                  "main", std::nullopt);
    REQUIRE(line.has_value());
    CHECK_FALSE(line->contains("@everyone"));
    CHECK(line->contains("\\*\\*bold\\*\\*"));
    CHECK(line->contains("x\\_y\\_"));
}

TEST_CASE("the world upgrade shows its progress", "[minecraft]") {
    CHECK(render_upgrade("main", 0.45) == "🛠️ **main** is upgrading its world: ▰▰▰▰▰▱▱▱▱▱ 45%");
    CHECK(render_upgrade_done("main") == "🛠️ **main** upgraded its world: ▰▰▰▰▰▰▰▰▰▰ 100%");
    CHECK(render_upgrade_failed("main", "no space") == "⚠️ **main** couldn't upgrade its world: no space");
}

TEST_CASE("a Discord message goes into the game on one line, tagged", "[minecraft]") {
    CHECK(bridge_literal("Lati", "hello\nthere") == "[Discord] Lati: hello there");
    const nlohmann::json component = bridge_component("Lati", "hi");
    REQUIRE(component.is_array());
    CHECK(component[0]["text"] == "[Discord] ");
    CHECK(component[1]["text"] == "Lati: ");
    CHECK(component[2]["text"] == "hi");
    CHECK(bridge_literal("Lati", std::string(1000, 'a')).size() < 300);
}

TEST_CASE("settings take their own kind of value", "[minecraft]") {
    REQUIRE(find_setting("Difficulty") != nullptr);
    CHECK(find_setting("autosave") == nullptr);
    CHECK(parse_setting_value(*find_setting("difficulty"), "HARD") == nlohmann::json("hard"));
    CHECK_FALSE(parse_setting_value(*find_setting("difficulty"), "impossible").has_value());
    CHECK(parse_setting_value(*find_setting("allow_flight"), "on") == nlohmann::json(true));
    CHECK(parse_setting_value(*find_setting("max_players"), "20") == nlohmann::json(20));
    CHECK_FALSE(parse_setting_value(*find_setting("max_players"), "-1").has_value());
    CHECK_FALSE(parse_setting_value(*find_setting("max_players"), "lots").has_value());
    CHECK(parse_setting_value(*find_setting("motd"), "  hi  ") == nlohmann::json("hi"));
    CHECK(parse_setting_value(*find_setting("game_mode"), "creative") == nlohmann::json("creative"));
    // Every setting is one the server has.
    for (const setting_info& each : server_settings()) {
        CHECK_FALSE(each.param.empty());
    }
}

TEST_CASE("game rules take true and false, or a number", "[minecraft]") {
    CHECK(parse_gamerule_value("boolean", "true") == nlohmann::json(true));
    CHECK(parse_gamerule_value("boolean", "off") == nlohmann::json(false));
    CHECK_FALSE(parse_gamerule_value("boolean", "3").has_value());
    CHECK(parse_gamerule_value("integer", "300") == nlohmann::json(300));
    CHECK_FALSE(parse_gamerule_value("integer", "many").has_value());
    CHECK(show_value(true) == "on");
    CHECK(show_value(3) == "3");
    CHECK(show_value("hard") == "hard");
}

TEST_CASE("a ban shows who, why, until when and by whom", "[minecraft]") {
    const nlohmann::json ban = {
        {"player", {{"name", "Griefer"}}}, {"reason", "lava"}, {"expires", "2026-12-12T05:00:00Z"}, {"source", "Discord: Lati"}};
    CHECK(render_ban(ban) == "**Griefer** — lava · until 2026-12-12T05:00 · by Discord: Lati");
}

TEST_CASE("an emote the bot has shows in chat, matched by name, and the rest stays text", "[minecraft]") {
    const emote_lookup emotes = [](std::string_view name) -> std::optional<std::string> {
        if (name == "kekw") return "<:kekw_2:902>";
        if (name == "party_parrot") return "<a:party_parrot:903>";
        return std::nullopt;
    };
    CHECK(render_chat_text("lol :kekw:", emotes) == "lol <:kekw_2:902>");
    CHECK(render_chat_text(":party_parrot::kekw:", emotes) == "<a:party_parrot:903><:kekw_2:902>");
    // Underscores outside an emote are still escaped, and one the bot
    // doesn't have stays as written.
    CHECK(render_chat_text("a_b :nope: :kekw:", emotes) == "a\\_b :nope: <:kekw_2:902>");
    // A colon that closes something else can open an emote.
    CHECK(render_chat_text("at 12:30 :kekw:", emotes) == "at 12:30 <:kekw_2:902>");
    CHECK(render_chat_text("::kekw:: :kekw", emotes) == ":<:kekw_2:902>: :kekw");
    // Not a name Discord allows: too short, or with other characters.
    CHECK(render_chat_text(":k: :ke kw:", emotes) == ":k: :ke kw:");
    // Without the bot's copies, it's all text.
    CHECK(render_chat_text("lol :kekw:", {}) == "lol :kekw:");
    CHECK(render_feed(server_events::chat{.who = {.id = {}, .name = "Steve"}, .text = "gg :kekw:", .emote = false}, "main", std::nullopt,
                      emotes) == "**<Steve>** gg <:kekw_2:902>");
}
