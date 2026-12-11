#include "ideas/module.hpp"

#include "core/commands/registry.hpp"
#include "core/modules/host.hpp"
#include "core/ui/panel_routes.hpp"
#include "idea_command.hpp"
#include "ideas.hpp"

#include <array>
#include <memory>
#include <string_view>

namespace latibot::events {
namespace {

// Append only: once a version has shipped, its SQL is never edited, and a
// change becomes the next version.
constexpr std::array<db::migration, 1> ideas_steps{{
    {.version = 1, .name = "ideas", .sql = R"sql(
        -- What somebody suggested for the bot with /idea.
        CREATE TABLE ideas (
            id          INTEGER PRIMARY KEY,
            guild_id    INTEGER NOT NULL,

            -- Who suggested it, and their name then, for an export read
            -- outside Discord and for somebody who has since left.
            author_id   INTEGER NOT NULL,
            author_name TEXT    NOT NULL,

            text        TEXT    NOT NULL,

            -- 'open', 'planned', 'done' or 'declined'.
            status      TEXT    NOT NULL DEFAULT 'open',

            -- The admins' own words on it; empty for none.
            note        TEXT    NOT NULL DEFAULT '',

            -- Unix seconds.
            created_at  INTEGER NOT NULL,
            updated_at  INTEGER NOT NULL
        );

        CREATE INDEX ideas_by_guild ON ideas (guild_id);
     )sql"},
}};

constexpr std::string_view module_name = "ideas";

class ideas_module final : public modules::module {
public:
    explicit ideas_module(modules::host& bot) : store_(bot.database()), panel_(store_) {}

    [[nodiscard]] auto name() const -> std::string_view override { return module_name; }
    [[nodiscard]] auto schema() const -> std::span<const db::migration> override { return ideas_steps; }

    auto start(modules::host& bot) -> void override {
        bot.slash_commands().add(std::make_unique<commands::idea_command>(store_, bot.clock()));
        bot.slash_commands().add(std::make_unique<commands::ideas_command>(store_, bot.clock()));
        bot.panels().add(panel_, {commands::ideas_list_view}, module_name);
    }

private:
    idea_store store_;
    commands::ideas_panel panel_;
};

} // namespace

auto ideas_schema() noexcept -> db::module_schema {
    return {.module = module_name, .steps = ideas_steps};
}

} // namespace latibot::events

namespace latibot::ideas {

auto make_module(modules::host& bot) -> std::unique_ptr<modules::module> {
    return std::make_unique<events::ideas_module>(bot);
}

} // namespace latibot::ideas
