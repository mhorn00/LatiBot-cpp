// The minecraft module: what it brings to the bot when it starts
// (docs/modules/Module_Plan_Final.md §4, src/modules/minecraft/docs/Minecraft.md).

#include "minecraft/module.hpp"

#include "core/commands/registry.hpp"
#include "core/modules/module.hpp"
#include "minecraft_config.hpp"

#include "support/module_readme.hpp"
#include "support/scoped_env.hpp"
#include "support/test_host.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <set>
#include <string>

using latibot::modules::host;
using latibot::modules::module_list;
using latibot::testing::test_host;

namespace {

auto start_minecraft(test_host& bot) -> module_list {
    return latibot::modules::start_modules(
        [](host& with) {
            module_list made;
            made.push_back(latibot::minecraft::make_module(with));
            return made;
        },
        bot, bot.offered);
}

auto readme() -> std::filesystem::path {
    return std::filesystem::path(LATIBOT_MODULE_DIR) / "README.md";
}

} // namespace

TEST_CASE("the minecraft module adds /mc and /mcadmin, and keeps up with the server", "[minecraft]") {
    test_host bot;
    const module_list modules = start_minecraft(bot);

    REQUIRE(modules.size() == 1);
    CHECK(modules.front()->name() == "minecraft");
    CHECK(bot.registry.find("mc") != nullptr);
    REQUIRE(bot.registry.find("mcadmin") != nullptr);
    CHECK(bot.registry.find("mcadmin")->info().default_member_permissions == dpp::permission(dpp::p_administrator));
    CHECK(bot.asked_sections.contains("minecraft"));
    // With no server in the config there is nothing to connect to, and no
    // secret to mask.
    CHECK(bot.secrets.empty());
}

TEST_CASE("the minecraft README lists what the module registers", "[minecraft]") {
    test_host bot;
    const auto before = latibot::testing::table_names(bot.data);
    const module_list modules = start_minecraft(bot);

    CHECK(latibot::testing::readme_row(readme(), "Commands") == latibot::testing::command_names(bot.registry));
    CHECK(latibot::testing::readme_row(readme(), "Discord events") == std::set<std::string>(bot.listeners.begin(), bot.listeners.end()));

    std::set<std::string> timers;
    for (const auto& each : bot.timers) {
        timers.insert(each.name);
    }
    CHECK(latibot::testing::readme_row(readme(), "Timers") == timers);
    CHECK(latibot::testing::readme_row(readme(), "Tables") == latibot::testing::table_names(bot.data, before));

    std::set<std::string> keys;
    for (const auto& each : latibot::minecraft::minecraft_section().keys()) {
        keys.insert("minecraft." + std::string(each.name()));
    }
    CHECK(latibot::testing::readme_row(readme(), "Config section") == keys);

    CHECK(latibot::testing::readme_row(readme(), "Panels").empty());
    CHECK(bot.routes.views().empty());
    CHECK(latibot::testing::readme_row(readme(), "Message stages").empty());
    CHECK(bot.stages.size() == 0);
}

TEST_CASE("a server in the config with its secret missing doesn't connect", "[minecraft]") {
    const latibot::testing::scoped_env no_secret("MINECRAFT_SECRET_MAIN", nullptr);
    test_host bot;
    bot.bootstrap_settings.sections["minecraft"] = {{"management_url", "wss://192.168.1.54:25585"}};
    const module_list modules = start_minecraft(bot);
    CHECK(bot.secrets.empty());
}
