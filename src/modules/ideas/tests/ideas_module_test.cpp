// Ideas as a module: what it brings to the bot when it starts
// (docs/modules/Module_Plan_Final.md §4, src/modules/ideas/docs/Ideas.md).

#include "ideas/module.hpp"

#include "core/commands/registry.hpp"
#include "core/db/schema_versions.hpp"
#include "core/modules/module.hpp"
#include "core/ui/panel_routes.hpp"
#include "ideas.hpp"

#include "support/module_readme.hpp"
#include "support/test_host.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <set>
#include <string>

using latibot::modules::host;
using latibot::modules::module_list;
using latibot::testing::test_host;

namespace {

auto start_ideas(test_host& bot) -> module_list {
    return latibot::modules::start_modules(
        [](host& with) {
            module_list made;
            made.push_back(latibot::ideas::make_module(with));
            return made;
        },
        bot, bot.offered);
}

} // namespace

TEST_CASE("the ideas module adds /idea, /ideas and the list's buttons", "[ideas]") {
    test_host bot;
    const module_list modules = start_ideas(bot);

    REQUIRE(modules.size() == 1);
    CHECK(modules.front()->name() == "ideas");
    CHECK(bot.registry.find("idea") != nullptr);
    CHECK(bot.registry.find("ideas") != nullptr);
    CHECK(bot.routes.claimed("ideas"));
    CHECK(latibot::events::idea_store(bot.data).list(dpp::snowflake{1}, latibot::events::idea_filter::all).empty());
}

TEST_CASE("the ideas README lists what the module registers", "[ideas]") {
    // The README is how a reviewer learns what the module adds
    // (docs/modules/Module_Plan_Final.md §11), so it cannot fall behind.
    const std::filesystem::path readme = std::filesystem::path(LATIBOT_MODULE_DIR) / "README.md";
    test_host bot;
    const auto before = latibot::testing::table_names(bot.data);
    const module_list modules = start_ideas(bot);

    CHECK(latibot::testing::readme_row(readme, "Commands") == latibot::testing::command_names(bot.registry));
    const auto views = bot.routes.views();
    CHECK(latibot::testing::readme_row(readme, "Panels") == std::set<std::string>(views.begin(), views.end()));
    CHECK(latibot::testing::readme_row(readme, "Tables") == latibot::testing::table_names(bot.data, before));

    // The rows that say "none".
    CHECK(latibot::testing::readme_row(readme, "Message stages").empty());
    CHECK(bot.stages.size() == 0);
    CHECK(latibot::testing::readme_row(readme, "Discord events").empty());
    CHECK(bot.listeners.empty());
    CHECK(latibot::testing::readme_row(readme, "Timers").empty());
    CHECK(bot.timers.empty());
    CHECK(latibot::testing::readme_row(readme, "Config section").empty());
    CHECK(bot.asked_sections.empty());
    CHECK(bot.wanted_intents == 0);
}
