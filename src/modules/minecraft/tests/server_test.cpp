// The server as the bot knows it: connecting, the feed, watches, linking,
// and what the commands send (src/modules/minecraft/docs/Minecraft.md).

#include "server.hpp"

#include "core/db/schema_versions.hpp"
#include "core/util/text.hpp"
#include "fake_transport.hpp"

#include "support/finished_within.hpp"
#include "support/test_host.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace latibot::minecraft;
using latibot::testing::fake_transport;
using latibot::testing::finished_within;
using latibot::testing::test_host;
using namespace std::chrono_literals;

namespace {

constexpr dpp::snowflake guild{10};
constexpr dpp::snowflake feed{20};
constexpr dpp::snowflake alice{100};
constexpr dpp::snowflake bob{200};

const nlohmann::json steve = {{"id", "c29b7b1f-ff1e-31fc-9889-ff5d887d66f1"}, {"name", "Steve"}};
const nlohmann::json alex = {{"id", "11111111-2222-3333-4444-555555555555"}, {"name", "Alex"}};

auto configured() -> minecraft_config {
    return {.name = "main",
            .management_url = "wss://192.168.1.54:25585",
            .management_certificate = {},
            .rcon_address = {},
            .control_command = {}};
}

/// A schema offering vanilla's methods, and these.
auto schema_with(std::initializer_list<std::string_view> extra) -> nlohmann::json {
    nlohmann::json methods = nlohmann::json::array();
    for (const std::string_view each : {methods::status, methods::players, methods::system_message, methods::allowlist_add}) {
        methods.push_back({{"name", each}});
    }
    for (const std::string_view each : extra) {
        methods.push_back({{"name", each}});
    }
    return {{"openrpc", "1.3.2"}, {"info", {{"version", "3.1.0"}}}, {"methods", methods}};
}

auto state(bool started, nlohmann::json players) -> nlohmann::json {
    return {{"started", started}, {"players", std::move(players)}, {"version", {{"name", "26.3"}, {"protocol", 777}}}};
}

auto await(dpp::task<reply> task) -> reply {
    auto done = finished_within(std::move(task), 5s);
    REQUIRE(done.has_value());
    return *done;
}

struct harness {
    test_host bot;
    account_store accounts{bot.data};
    watch_store watches{bot.data};
    fake_transport transport;
    std::vector<std::pair<dpp::snowflake, std::string>> dms;
    std::unique_ptr<minecraft_server> server;

    explicit harness(minecraft_config config = configured()) {
        latibot::db::apply_schema(bot.data, {.module = "minecraft", .steps = minecraft_schema()});
        bot.bootstrap_settings.trusted_guilds = {guild};
        bot.guild_settings.set(guild, setting_keys::feed_channel, feed.str());
        server = std::make_unique<minecraft_server>(bot, std::move(config), "secret", "", accounts, watches);
        server->use(&transport);
        transport.deliver = [this](std::string_view text) { server->on_text(text); };
        server->direct_message = [this](dpp::snowflake user, std::string text) { dms.emplace_back(user, std::move(text)); };
    }

    harness(const harness&) = delete;
    auto operator=(const harness&) -> harness& = delete;
    harness(harness&&) = delete;
    auto operator=(harness&&) -> harness& = delete;

    /// Anything still waiting on the server fails as the bot goes, and
    /// whatever it tries next fails at once, so every task ends.
    ~harness() {
        transport.open = false;
        server.reset();
    }

    /// Connects, to a server offering `extra` too, answering everything the
    /// bot asks on connecting.
    auto connect(bool started, nlohmann::json players, std::initializer_list<std::string_view> extra = {}) -> void {
        server->on_open();
        REQUIRE(transport.answer(methods::discover, schema_with(extra)));
        REQUIRE(transport.answer(methods::status, state(started, players)));
        if (started) REQUIRE(transport.answer(methods::gamerules, nlohmann::json::array()));
        REQUIRE(transport.answer(methods::status, state(started, players)));
        for (const std::string_view each : extra) {
            if (each == methods::performance) REQUIRE(transport.answer(each, {{"mspt", 10.0}, {"tps", 20.0}, {"uptime_seconds", 60}}));
            if (each == methods::world) {
                REQUIRE(transport.answer(each, {{"day", 3}, {"time_of_day", 1000}, {"raining", false}, {"thundering", false}}));
            }
        }
    }

    [[nodiscard]] auto feed_posts() const -> std::vector<std::string> {
        std::vector<std::string> said;
        for (const auto& each : bot.posted) {
            if (each.channel_id == feed) said.push_back(each.content);
        }
        return said;
    }
};

} // namespace

TEST_CASE("connecting asks what the server offers and how it is", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array({steve}), {methods::performance});
    CHECK(test.server->connected());
    CHECK(test.server->offers(methods::performance));
    CHECK_FALSE(test.server->offers(methods::restart));
    CHECK(test.server->online_names() == std::vector<std::string>{"Steve"});

    auto asking = test.server->status();
    REQUIRE(test.transport.answer(methods::performance, {{"mspt", 11.0}, {"tps", 20.0}, {"uptime_seconds", 120}}));
    const reply shown = await(std::move(asking));
    CHECK(shown.text == "🟢 **main** is up · 26.3\n**1 on:** Steve\n-# 20.0 TPS · 11.0 ms a tick · up 2m");
}

TEST_CASE("the status, once connected", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array({steve}));
    const reply shown = await(test.server->status());
    CHECK(shown.text == "🟢 **main** is up · 26.3\n**1 on:** Steve");
}

TEST_CASE("joins and leaves go to the feed of every trusted server that has one", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());

    test.transport.notify("minecraft:notification/players/joined", steve);
    test.bot.fake_clock.advance(5min);
    test.transport.notify("minecraft:notification/players/left", steve);

    CHECK(test.feed_posts() == std::vector<std::string>{"**Steve** joined the game", "**Steve** left the game (on for 5m)"});
    CHECK(test.server->online_names().empty());
}

TEST_CASE("a server without a feed channel set hears nothing", "[minecraft]") {
    harness test;
    static_cast<void>(test.bot.guild_settings.erase(guild, setting_keys::feed_channel));
    test.connect(true, nlohmann::json::array());
    test.transport.notify("minecraft:notification/players/joined", steve);
    CHECK(test.bot.posted.empty());
}

TEST_CASE("lati-core's chat and deaths reach the feed", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array({steve}));
    test.transport.notify("lati-core:notification/players/chat", {{"player", steve}, {"text", "hi all"}, {"kind", "chat"}});
    test.transport.notify("lati-core:notification/players/died", {{"player", steve}, {"message", "Steve fell from a high place"}});
    CHECK(test.feed_posts() == std::vector<std::string>{"**<Steve>** hi all", "💀 Steve fell from a high place"});
}

TEST_CASE("chat in the feed shows the emotes the bot has", "[minecraft]") {
    harness test;
    test.server->find_emote = [](std::string_view name) -> std::optional<std::string> {
        return name == "wave" ? std::optional<std::string>("<:wave:77>") : std::nullopt;
    };
    test.connect(true, nlohmann::json::array({steve}));
    test.transport.notify("lati-core:notification/players/chat", {{"player", steve}, {"text", "hi :wave: :nope:"}, {"kind", "chat"}});
    CHECK(test.feed_posts() == std::vector<std::string>{"**<Steve>** hi <:wave:77> :nope:"});
}

TEST_CASE("a watcher hears once that someone joined, and not about their own accounts", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    REQUIRE(test.watches.add(alice, "Steve"));
    REQUIRE(test.watches.add(bob, ""));
    // Steve is Bob's own account.
    REQUIRE_FALSE(
        test.accounts.link({.user_id = bob, .uuid = steve["id"].get<std::string>(), .name = "Steve", .linked_at = {}, .linked_by = bob})
            .has_value());

    test.transport.notify("minecraft:notification/players/joined", steve);
    REQUIRE(test.dms.size() == 1);
    CHECK(test.dms.front().first == alice);
    CHECK(test.dms.front().second == "**Steve** just joined **main**");

    // Rejoining at once tells nobody again.
    test.transport.notify("minecraft:notification/players/left", steve);
    test.transport.notify("minecraft:notification/players/joined", steve);
    CHECK(test.dms.size() == 1);

    test.bot.fake_clock.advance(11min);
    test.transport.notify("minecraft:notification/players/joined", alex);
    test.transport.notify("minecraft:notification/players/joined", steve);
    // Bob hears of Alex; Alice of Steve again.
    CHECK(test.dms.size() == 3);
}

TEST_CASE("contact lost without warning is said after a minute, and its return too", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    test.server->on_closed();
    CHECK_FALSE(test.server->connected());

    test.server->sweep();
    CHECK(test.feed_posts().empty());
    test.bot.fake_clock.advance(61s);
    test.server->sweep();
    CHECK(test.feed_posts() == std::vector<std::string>{"⚠️ lost touch with **main**: it may have crashed"});

    test.connect(true, nlohmann::json::array());
    CHECK(test.feed_posts().back() == "🟢 back in touch with **main**");
}

TEST_CASE("a server that said it was stopping isn't lost when it goes", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    test.transport.notify("minecraft:notification/server/stopping");
    test.server->on_closed();
    test.bot.fake_clock.advance(5min);
    test.server->sweep();
    CHECK(test.feed_posts() == std::vector<std::string>{"🔴 **main** is stopping"});
}

TEST_CASE("linking looks the name up with Mojang, and allowlists the account", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    test.bot.fake_http.queue(200, R"({"id":"c29b7b1fff1e31fc9889ff5d887d66f1","name":"Steve"})");

    auto linking = test.server->link(alice, " steve ", alice);
    REQUIRE(test.bot.fake_http.requests.size() == 1);
    CHECK(test.bot.fake_http.requests.front().url == "https://api.mojang.com/users/profiles/minecraft/steve");

    const auto calls = test.transport.waiting(methods::allowlist_add);
    REQUIRE(calls.size() == 1);
    CHECK(calls.front()["params"] == nlohmann::json::array({nlohmann::json::array({steve})}));
    REQUIRE(test.transport.answer(methods::allowlist_add, nlohmann::json::array({steve})));

    const reply said = await(std::move(linking));
    CHECK(said.text == "linked **Steve** and put it on the allowlist");
    CHECK(test.accounts.find("Steve")->user_id == alice);
}

TEST_CASE("linking a name nobody has, or somebody else's account, is refused", "[minecraft]") {
    harness test;
    test.bot.fake_http.queue(204, "");
    CHECK(await(test.server->link(alice, "Nobody_Here", alice)).text == "no Minecraft account is called **Nobody\\_Here**");

    REQUIRE_FALSE(
        test.accounts.link({.user_id = bob, .uuid = steve["id"].get<std::string>(), .name = "Steve", .linked_at = {}, .linked_by = bob})
            .has_value());
    test.bot.fake_http.queue(200, R"({"id":"c29b7b1fff1e31fc9889ff5d887d66f1","name":"Steve"})");
    const reply said = await(test.server->link(alice, "Steve", alice));
    CHECK(said.refused);
    CHECK(said.text == "**Steve** is already linked to <@200>");

    CHECK(await(test.server->link(alice, "not a name!", alice)).refused);
}

TEST_CASE("an account linked while the server is down is allowlisted when it's back", "[minecraft]") {
    harness test;
    test.bot.fake_http.queue(200, R"({"id":"c29b7b1fff1e31fc9889ff5d887d66f1","name":"Steve"})");
    CHECK(await(test.server->link(alice, "Steve", alice)).text.contains("I'll put it on the allowlist when I can"));

    test.server->on_open();
    REQUIRE(test.transport.answer(methods::discover, schema_with({})));
    REQUIRE(test.transport.answer(methods::status, state(true, nlohmann::json::array())));
    REQUIRE(test.transport.answer(methods::gamerules, nlohmann::json::array()));
    REQUIRE(test.transport.answer(methods::allowlist, nlohmann::json::array({alex})));
    const auto added = test.transport.waiting(methods::allowlist_add);
    REQUIRE(added.size() == 1);
    CHECK(added.front()["params"] == nlohmann::json::array({nlohmann::json::array({steve})}));
    REQUIRE(test.transport.answer(methods::allowlist_add, nlohmann::json::array({alex, steve})));
}

TEST_CASE("restarting asks lati-core when it's there, which warns everyone", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array(), {methods::restart});
    auto restarting = test.server->restart("Lati", "updates");
    const auto calls = test.transport.waiting(methods::restart);
    REQUIRE(calls.size() == 1);
    CHECK(calls.front()["params"] == nlohmann::json::array({"updates (Lati)"}));
    REQUIRE(test.transport.answer(methods::restart, true));
    CHECK(await(std::move(restarting)).text.starts_with("restarting **main** once lati-core has warned everyone"));
}

TEST_CASE("without lati-core or a control command, there's no restarting or starting", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    CHECK(await(test.server->restart("Lati", "")).refused);
    CHECK(await(test.server->start("Lati")).refused);
    CHECK(await(test.server->console("list", "Lati")).text == "there's no `rcon_address` in my config");
}

TEST_CASE("stopping warns whoever's on, then stops", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array({steve}));
    auto stopping = test.server->stop("Lati");
    const auto warned = test.transport.waiting(methods::system_message);
    REQUIRE(warned.size() == 1);
    CHECK(warned.front()["params"][0]["message"]["literal"] == "The server is stopping, asked for from Discord by Lati.");
    REQUIRE(test.transport.answer(methods::system_message, true));
    REQUIRE(test.transport.answer(methods::stop, true));
    CHECK(await(std::move(stopping)).text == "stopping **main**. `/mcadmin start` brings it back.");
}

TEST_CASE("a setting is checked before it's sent", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    CHECK(await(test.server->set_setting("difficulty", "impossible")).refused);
    CHECK(test.transport.waiting("minecraft:serversettings/difficulty/set").empty());

    auto setting = test.server->set_setting("difficulty", "Hard");
    const auto calls = test.transport.waiting("minecraft:serversettings/difficulty/set");
    REQUIRE(calls.size() == 1);
    CHECK(calls.front()["params"] == nlohmann::json::array({"hard"}));
    REQUIRE(test.transport.answer("minecraft:serversettings/difficulty/set", "hard"));
    CHECK(await(std::move(setting)).text == "`difficulty` is now **hard**");
}

TEST_CASE("kicking somebody who isn't on says so", "[minecraft]") {
    harness test;
    test.connect(true, nlohmann::json::array());
    auto kicking = test.server->kick("Steve", "bye");
    const auto calls = test.transport.waiting(methods::kick);
    REQUIRE(calls.size() == 1);
    CHECK(calls.front()["params"][0][0]["message"]["literal"] == "bye");
    REQUIRE(test.transport.answer(methods::kick, nlohmann::json::array()));
    CHECK(await(std::move(kicking)).text == "nobody called **Steve** is on");
}

TEST_CASE("the chat bridge sends styled text through lati-core, or plain text without it", "[minecraft]") {
    SECTION("with lati-core") {
        harness test;
        test.connect(true, nlohmann::json::array({steve}), {methods::styled_message});
        test.server->relay_to_game("Lati", "hello");
        const auto sent = test.transport.waiting(methods::styled_message);
        REQUIRE(sent.size() == 1);
        CHECK(sent.front()["params"][0]["component"] == bridge_component("Lati", "hello"));
    }
    SECTION("without") {
        harness test;
        test.connect(true, nlohmann::json::array({steve}));
        test.server->relay_to_game("Lati", "hello");
        const auto sent = test.transport.waiting(methods::system_message);
        REQUIRE(sent.size() == 1);
        CHECK(sent.front()["params"][0]["message"]["literal"] == "[Discord] Lati: hello");
    }
    SECTION("with nobody on to read it") {
        harness test;
        test.connect(true, nlohmann::json::array());
        test.server->relay_to_game("Lati", "hello");
        CHECK(test.transport.waiting(methods::system_message).empty());
    }
}

TEST_CASE("only the feed channel of a trusted server, with the bridge on, is bridged", "[minecraft]") {
    harness test;
    CHECK(test.server->set_feed(guild, feed, true).text.contains("goes into the game"));
    CHECK(test.server->bridged(guild, feed));
    CHECK_FALSE(test.server->bridged(guild, dpp::snowflake{21}));
    CHECK_FALSE(test.server->bridged(dpp::snowflake{11}, feed));
    CHECK(test.server->set_feed(guild, std::nullopt, false).text == "the Minecraft feed is off here");
    CHECK_FALSE(test.server->bridged(guild, feed));
}
