#include "idea_command.hpp"

#include "core/commands/registry.hpp"
#include "core/db/database.hpp"
#include "core/ui/paginator.hpp"
#include "core/util/text.hpp"

#include "mocks/mock_clock.hpp"
#include "support/discord_limits.hpp"
#include "support/schema.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <variant>
#include <vector>

using latibot::commands::describe_idea_line;
using latibot::commands::export_ideas;
using latibot::commands::idea_choices;
using latibot::commands::parse_idea_id;
using latibot::commands::render_idea;
using latibot::commands::render_idea_list;
using latibot::events::idea;
using latibot::events::idea_counts;
using latibot::events::idea_filter;
using latibot::events::idea_status;

namespace {

auto at(std::int64_t seconds) -> std::chrono::sys_seconds {
    return std::chrono::sys_seconds{std::chrono::seconds{seconds}};
}

auto numbered(std::int64_t id, std::string text, idea_status status = idea_status::open) -> idea {
    return {.id = id,
            .guild_id = dpp::snowflake{1000},
            .author_id = dpp::snowflake{42},
            .author_name = "Lati",
            .text = std::move(text),
            .status = status,
            .note = {},
            .created_at = at(1'800'000'000),
            .updated_at = at(1'800'000'000)};
}

} // namespace

TEST_CASE("an idea is named by its number, with or without a #", "[ideas]") {
    CHECK(parse_idea_id("12") == 12);
    CHECK(parse_idea_id(" #7 ") == 7);
    CHECK_FALSE(parse_idea_id(""));
    CHECK_FALSE(parse_idea_id("0"));
    CHECK_FALSE(parse_idea_id("-3"));
    CHECK_FALSE(parse_idea_id("12 cats"));
    CHECK_FALSE(parse_idea_id("cats"));
}

TEST_CASE("a line of the list names the idea, its author and its first line", "[ideas]") {
    const std::string line = describe_idea_line(numbered(12, "play a sound\nwhen someone joins"), false);

    CHECK(line.starts_with("`#12`"));
    CHECK(line.contains("play a sound"));
    CHECK_FALSE(line.contains("when someone joins"));
    CHECK(line.contains("…"));
    CHECK(line.contains("<@42>"));
    CHECK(line.contains("<t:1800000000:d>"));
    CHECK_FALSE(line.contains("open"));

    // Its status, when the list mixes them, and a mark for a note.
    idea noted = numbered(3, "x", idea_status::planned);
    noted.note = "next week";
    const std::string mixed = describe_idea_line(noted, true);
    CHECK(mixed.contains("*planned*"));
    CHECK(mixed.contains("📝"));
}

TEST_CASE("a line of the list cannot ping or break out of its markdown", "[ideas]") {
    const std::string line = describe_idea_line(numbered(1, "@everyone **look** at this"), false);
    CHECK_FALSE(line.contains("@everyone"));
    CHECK_FALSE(line.contains("**look**"));
}

TEST_CASE("an empty list says how to suggest one, or how to see the rest", "[ideas]") {
    const dpp::message nothing = render_idea_list({}, idea_counts{}, idea_filter::active, 0);
    CHECK(nothing.content.contains("/idea"));
    CHECK(nothing.components.empty());

    const dpp::message elsewhere = render_idea_list({}, idea_counts{0, 0, 3, 0}, idea_filter::active, 0);
    CHECK(elsewhere.content.contains("3 done"));
    CHECK(elsewhere.content.contains("with a status"));
}

TEST_CASE("a long list pages, and its buttons remember the filter", "[ideas]") {
    std::vector<idea> ideas;
    for (std::int64_t id = 1; id <= 25; ++id) {
        ideas.push_back(numbered(id, std::string(900, 'x'), idea_status::done));
    }
    const dpp::message first = render_idea_list(ideas, idea_counts{0, 0, 25, 0}, idea_filter::done, 0);
    latibot::testing::check_message_fits(first);
    CHECK(first.content.contains("Ideas: done"));
    CHECK(first.content.contains("`#1`"));
    CHECK_FALSE(first.content.contains("`#11`"));
    CHECK(first.content.contains("Page 1 of 3"));
    REQUIRE(first.components.size() == 1);

    const auto next = latibot::ui::decode(first.components.front().components.back().custom_id);
    REQUIRE(next);
    CHECK(next->view == latibot::commands::ideas_list_view);
    CHECK(next->argument == "done");
    CHECK(next->page == 1);

    // A stale button past the end shows the last page.
    const dpp::message last = render_idea_list(ideas, idea_counts{0, 0, 25, 0}, idea_filter::done, 9);
    CHECK(last.content.contains("`#25`"));
    CHECK(last.content.contains("Page 3 of 3"));
}

TEST_CASE("one idea shows in full, with its note and who suggested it", "[ideas]") {
    idea shown = numbered(4, "line one\nline two", idea_status::declined);
    shown.note = "too loud";
    shown.updated_at = at(1'800'000'900);

    const std::string body = render_idea(shown);
    CHECK(body.contains("**Idea #4** · declined"));
    CHECK(body.contains("> line one\n> line two\n"));
    CHECK(body.contains("<@42> (Lati)"));
    CHECK(body.contains("**Note:** too loud"));
    CHECK(body.contains("changed <t:1800000900:R>"));

    // An idea nobody has touched says nothing about changes.
    CHECK_FALSE(render_idea(numbered(5, "fresh")).contains("changed"));
}

TEST_CASE("an export is Markdown with every idea in it", "[ideas]") {
    idea noted = numbered(2, "make it purple", idea_status::planned);
    noted.note = "after the release";
    const std::vector<idea> ideas{numbered(1, "  add /idea  "), noted};

    const std::string file = export_ideas(ideas, idea_filter::active, "Lati's server", at(1'800'000'000));
    CHECK(file.starts_with("# Ideas for LatiBot: open and planned\n"));
    CHECK(file.contains("From Lati's server, exported 2027-01-15. 2 ideas."));
    CHECK(file.contains("## #1 (open)\n\nadd /idea\n\nSuggested by Lati, 2027-01-15."));
    CHECK(file.contains("## #2 (planned)"));
    CHECK(file.contains("Note: after the release"));
}

TEST_CASE("completions put numbers first, then words, newest first", "[ideas]") {
    const std::vector<idea> ideas{numbered(1, "louder music"), numbered(12, "quiet hours"), numbered(21, "music in 1080p")};

    const auto values = [](const std::vector<dpp::command_option_choice>& choices) {
        std::vector<std::string> found;
        for (const auto& each : choices) {
            found.push_back(std::get<std::string>(each.value));
        }
        return found;
    };

    CHECK(values(idea_choices(ideas, "")) == std::vector<std::string>{"21", "12", "1"});
    CHECK(values(idea_choices(ideas, "#1")) == std::vector<std::string>{"12", "1", "21"});
    CHECK(values(idea_choices(ideas, "MUSIC")) == std::vector<std::string>{"21", "1"});

    const auto labelled = idea_choices(std::vector{numbered(7, std::string(300, 'y'))}, "");
    REQUIRE(labelled.size() == 1);
    CHECK(labelled.front().name.starts_with("#7 (open) yyy"));
    CHECK(latibot::util::character_count(labelled.front().name) <= 100);

    std::vector<idea> many;
    for (std::int64_t id = 1; id <= 40; ++id) {
        many.push_back(numbered(id, "x"));
    }
    CHECK(idea_choices(many, "").size() == 25);
}

TEST_CASE("anybody can suggest an idea, and those who can manage the server sort them", "[ideas]") {
    latibot::db::database db{":memory:"};
    latibot::testing::create_schema(db);
    latibot::db::apply_schema(db, latibot::events::ideas_schema());
    latibot::events::idea_store store{db};
    latibot::testing::mock_clock clock;

    const latibot::commands::idea_command idea(store, clock);
    CHECK_FALSE(idea.info().default_member_permissions);
    const dpp::slashcommand suggest = idea.build("idea", dpp::snowflake{1});
    REQUIRE(suggest.options.size() == 1);
    CHECK(suggest.options.front().name == "idea");
    CHECK(suggest.options.front().required);

    const latibot::commands::ideas_command ideas(store, clock);
    CHECK(ideas.info().default_member_permissions == dpp::permission(dpp::p_manage_guild));
    std::vector<std::string> paths = latibot::commands::subcommand_paths(ideas.build("ideas", dpp::snowflake{1}));
    std::ranges::sort(paths);
    CHECK(paths == std::vector<std::string>{"edit", "export", "list", "mark", "remove", "show"});
}
