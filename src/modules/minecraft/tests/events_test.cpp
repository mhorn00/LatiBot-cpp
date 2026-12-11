// Notifications read as events, and what a server offers
// (src/modules/minecraft/docs/Minecraft.md §5.2).

#include "events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

using namespace latibot::minecraft;

namespace {

auto params(const nlohmann::json& one) -> nlohmann::json {
    return nlohmann::json::array({one});
}

const nlohmann::json steve = {{"id", "C29B7B1F-FF1E-31FC-9889-FF5D887D66F1"}, {"name", "Steve"}};

} // namespace

TEST_CASE("a player has an id, a name, or both, and the id is lower case", "[minecraft]") {
    const auto read = parse_player(steve);
    REQUIRE(read.has_value());
    CHECK(read->id == "c29b7b1f-ff1e-31fc-9889-ff5d887d66f1");
    CHECK(read->name == "Steve");
    CHECK(parse_player({{"name", "Alex"}})->id.empty());
    CHECK_FALSE(parse_player(nlohmann::json::object()).has_value());
    CHECK_FALSE(parse_player("Steve").has_value());
    CHECK(to_json(player{.id = {}, .name = "Alex"}) == nlohmann::json{{"name", "Alex"}});
}

TEST_CASE("joins and leaves name the player", "[minecraft]") {
    const auto joined = decode_notification("minecraft:notification/players/joined", params(steve));
    REQUIRE(joined.has_value());
    CHECK(std::get<server_events::joined>(*joined).who.name == "Steve");

    const auto left = decode_notification("minecraft:notification/players/left", params(steve));
    REQUIRE(left.has_value());
    CHECK(std::get<server_events::left>(*left).who.name == "Steve");

    // Named rather than positional is read too.
    const auto named = decode_notification("minecraft:notification/players/joined", {{"player", steve}});
    REQUIRE(named.has_value());
    CHECK(std::get<server_events::joined>(*named).who.name == "Steve");

    CHECK_FALSE(decode_notification("minecraft:notification/players/joined", nlohmann::json::array()).has_value());
}

TEST_CASE("the server's starts, stops and heartbeats", "[minecraft]") {
    CHECK(std::holds_alternative<server_events::started>(*decode_notification("minecraft:notification/server/started", nullptr)));
    CHECK(std::holds_alternative<server_events::stopping>(*decode_notification("minecraft:notification/server/stopping", nullptr)));

    const auto heartbeat =
        decode_notification("minecraft:notification/server/status",
                            params({{"started", true}, {"players", {steve}}, {"version", {{"name", "26.3"}, {"protocol", 777}}}}));
    REQUIRE(heartbeat.has_value());
    const auto& state = std::get<server_events::status>(*heartbeat);
    CHECK(state.started);
    CHECK(state.version == "26.3");
    REQUIRE(state.players.size() == 1);
    CHECK(state.players.front().name == "Steve");

    // What this module doesn't use is nothing.
    CHECK_FALSE(decode_notification("minecraft:notification/server/saving", nullptr).has_value());
    CHECK_FALSE(decode_notification("minecraft:notification/bans/added", params({{"player", steve}})).has_value());
}

TEST_CASE("a world upgrade's progress is kept between 0 and 1", "[minecraft]") {
    const auto progress = decode_notification("minecraft:notification/world/upgrade_progress", params(0.25));
    CHECK(std::get<server_events::upgrade_progress>(*progress).done == 0.25);
    const auto over = decode_notification("minecraft:notification/world/upgrade_progress", params(1.5));
    CHECK(std::get<server_events::upgrade_progress>(*over).done == 1.0);
    const auto failed = decode_notification("minecraft:notification/world/upgrade_failed", params("out of disk"));
    CHECK(std::get<server_events::upgrade_failed>(*failed).reason == "out of disk");
}

TEST_CASE("lati-core's chat, deaths, advancements and restarts, as it sends them", "[minecraft]") {
    // The frames lati-core 0.6.0 sends, captured on its test server.
    const auto emote = decode_notification("lati-core:notification/players/chat",
                                           params({{"player", steve}, {"text", "waves at Discord"}, {"kind", "emote"}}));
    REQUIRE(emote.has_value());
    const auto& said = std::get<server_events::chat>(*emote);
    CHECK(said.who.name == "Steve");
    CHECK(said.text == "waves at Discord");
    CHECK(said.emote);

    const auto died = decode_notification("lati-core:notification/players/died",
                                          params({{"player", steve}, {"message", "Steve was blown up by Creeper"}}));
    CHECK(std::get<server_events::died>(*died).message == "Steve was blown up by Creeper");

    const auto made = decode_notification("lati-core:notification/players/advancement", params({{"player", steve},
                                                                                                {"id", "minecraft:story/mine_diamond"},
                                                                                                {"title", "Diamonds!"},
                                                                                                {"description", "Acquire diamonds"},
                                                                                                {"frame", "task"}}));
    const auto& advancement = std::get<server_events::advancement>(*made);
    CHECK(advancement.title == "Diamonds!");
    CHECK(advancement.frame == "task");

    const auto restart = decode_notification("lati-core:notification/server/restart_scheduled",
                                             params({{"reason", "testing the Discord bridge"}, {"delay_seconds", 5}}));
    const auto& scheduled = std::get<server_events::restart_scheduled>(*restart);
    CHECK(scheduled.reason == "testing the Discord bridge");
    CHECK(scheduled.delay_seconds == 5);
}

TEST_CASE("what main offers, from its own rpc.discover", "[minecraft]") {
    // Recorded from main (Minecraft 26.3, protocol 3.1.0) on 2026-12-10.
    std::ifstream file(std::filesystem::path(LATIBOT_MODULE_DIR) / "tests" / "fixtures" / "discover_26_3.json");
    REQUIRE(file);
    const nlohmann::json schema = nlohmann::json::parse(file);
    const std::vector<std::string> offered = discovered_methods(schema);

    CHECK(offered.size() == 89);
    // Every vanilla method this module calls is there.
    for (const std::string_view each : {methods::status, methods::save, methods::stop, methods::system_message, methods::players,
                                        methods::kick, methods::allowlist, methods::allowlist_add, methods::allowlist_remove, methods::bans,
                                        methods::ban_add, methods::ban_remove, methods::gamerules, methods::gamerule_update}) {
        CHECK(std::ranges::find(offered, each) != offered.end());
    }
    CHECK(std::ranges::find(offered, "minecraft:serversettings/difficulty/set") != offered.end());
    // lati-core wasn't on it then.
    CHECK(std::ranges::find(offered, methods::restart) == offered.end());
}

TEST_CASE("a Java account's name is 1 to 16 letters, digits and underscores", "[minecraft]") {
    CHECK(valid_player_name("Steve"));
    CHECK(valid_player_name("a_b_9"));
    CHECK(valid_player_name("abcdefghijklmnop"));
    CHECK_FALSE(valid_player_name("abcdefghijklmnopq"));
    CHECK_FALSE(valid_player_name(""));
    CHECK_FALSE(valid_player_name("no spaces"));
    CHECK_FALSE(valid_player_name("../etc"));
}
