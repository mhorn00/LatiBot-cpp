// The imagegen module: what it brings to the bot when it starts
// (docs/modules/Module_Plan_Final.md §4, src/modules/imagegen/docs/Image_Generation.md).

#include "imagegen/module.hpp"

#include "core/commands/registry.hpp"
#include "core/modules/module.hpp"
#include "imagegen_config.hpp"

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

auto start_imagegen(test_host& bot) -> module_list {
    return latibot::modules::start_modules(
        [](host& with) {
            module_list made;
            made.push_back(latibot::imagegen::make_module(with));
            return made;
        },
        bot, bot.offered);
}

auto readme() -> std::filesystem::path {
    return std::filesystem::path(LATIBOT_MODULE_DIR) / "README.md";
}

} // namespace

TEST_CASE("the imagegen module adds /imagine, /gallery and /imagegen", "[imagegen]") {
    const latibot::testing::scoped_env no_token("COMFY_BOT_TOKEN", nullptr);
    test_host bot;
    const module_list modules = start_imagegen(bot);

    REQUIRE(modules.size() == 1);
    CHECK(modules.front()->name() == "imagegen");
    CHECK(bot.registry.find("imagine") != nullptr);
    CHECK(bot.registry.find("gallery") != nullptr);
    REQUIRE(bot.registry.find("imagegen") != nullptr);
    CHECK(bot.registry.find("imagegen")->info().default_member_permissions == dpp::permission(dpp::p_manage_guild));
    CHECK(bot.asked_sections.contains("imagegen"));
    // No laptop in the config: nothing to mask.
    CHECK(bot.secrets.empty());
}

TEST_CASE("with a laptop in the config, its token is masked in the log channel", "[imagegen]") {
    const latibot::testing::scoped_env token("COMFY_BOT_TOKEN", "a-secret-token");
    test_host bot;
    bot.bootstrap_settings.sections["imagegen"] = {{"url", "http://192.168.1.10:8188"}};
    const module_list modules = start_imagegen(bot);
    CHECK(bot.secrets == std::vector<std::string>{"a-secret-token"});
}

TEST_CASE("the imagegen README lists what the module registers", "[imagegen]") {
    test_host bot;
    const auto before = latibot::testing::table_names(bot.data);
    const module_list modules = start_imagegen(bot);

    CHECK(latibot::testing::readme_row(readme(), "Commands") == latibot::testing::command_names(bot.registry));
    const auto views = bot.routes.views();
    CHECK(latibot::testing::readme_row(readme(), "Panels") == std::set<std::string>(views.begin(), views.end()));
    std::set<std::string> timers;
    for (const auto& each : bot.timers) {
        timers.insert(each.name);
    }
    CHECK(latibot::testing::readme_row(readme(), "Timers") == timers);
    CHECK(latibot::testing::readme_row(readme(), "Tables") == latibot::testing::table_names(bot.data, before));

    std::set<std::string> keys;
    for (const auto& each : latibot::imagegen::imagegen_section().keys()) {
        keys.insert("imagegen." + std::string(each.name()));
    }
    CHECK(latibot::testing::readme_row(readme(), "Config section") == keys);

    CHECK(latibot::testing::readme_row(readme(), "Message stages").empty());
    CHECK(bot.stages.size() == 0);
    CHECK(latibot::testing::readme_row(readme(), "Discord events").empty());
    CHECK(bot.listeners.empty());
    CHECK(bot.wanted_intents == 0);
}
