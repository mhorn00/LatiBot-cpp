#include "trigger_command.hpp"
#include "core/commands/registry.hpp"
#include "core/db/database.hpp"
#include "core/ui/paginator.hpp"
#include "core/util/text.hpp"

#include "support/discord_limits.hpp"
#include "support/schema.hpp"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <memory>

#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using latibot::commands::describe;
using latibot::commands::format_responses;
using latibot::commands::parse_responses;
using namespace std::chrono_literals;

TEST_CASE("responses are one per line", "[triggers]") {
    const auto responses = parse_responses("nice\nvery nice\n");

    REQUIRE(responses.size() == 2);
    CHECK(responses[0].text == "nice");
    CHECK(responses[0].weight == 1);
    CHECK(responses[1].text == "very nice");
}

TEST_CASE("a leading number and bar sets the weight", "[triggers]") {
    const auto responses = parse_responses("3 | common\nrare");

    REQUIRE(responses.size() == 2);
    CHECK(responses[0].text == "common");
    CHECK(responses[0].weight == 3);
    CHECK(responses[1].text == "rare");
    CHECK(responses[1].weight == 1);
}

TEST_CASE("a bar that is not a weight stays part of the response", "[triggers]") {
    // People write "a | b" meaning the text, and losing half of it would be
    // worse than not supporting weights at all.
    const auto responses = parse_responses("this | that\n|leading bar");

    REQUIRE(responses.size() == 2);
    CHECK(responses[0].text == "this | that");
    CHECK(responses[0].weight == 1);
    CHECK(responses[1].text == "|leading bar");
}

TEST_CASE("blank lines are skipped", "[triggers]") {
    const auto responses = parse_responses("\n\nnice\n   \n\nalso nice\n\n");

    REQUIRE(responses.size() == 2);
    CHECK(responses[0].text == "nice");
    CHECK(responses[1].text == "also nice");
}

TEST_CASE("nothing usable parses to nothing", "[triggers]") {
    // The command turns this into an error rather than saving a trigger that
    // matches and then has nothing to say.
    CHECK(parse_responses("").empty());
    CHECK(parse_responses("   \n\t\n").empty());
}

TEST_CASE("responses round trip through their text form", "[triggers]") {
    const std::string original = "3 | common\nrare";
    const auto responses = parse_responses(original);

    // The weight is only written back when it is not the default, so editing
    // a trigger nobody weighted does not add noise to the box.
    CHECK(format_responses(responses) == original);
    CHECK(format_responses(parse_responses("just this")) == "just this");
}

TEST_CASE("a trigger describes itself in one line", "[triggers]") {
    latibot::events::trigger entry{.id = 7,
                                   .guild_id = dpp::snowflake{1},
                                   .pattern = "420",
                                   .mode = latibot::events::match_mode::whole_word,
                                   .cooldown = 30s,
                                   .enabled = true,
                                   .responses = {{.text = "nice", .weight = 1}}};

    CHECK(describe(entry) == "`7` **420** (whole word, 30s) -> 1 response");

    SECTION("a zero cooldown says so rather than showing 0s") {
        entry.cooldown = 0s;
        CHECK(describe(entry) == "`7` **420** (whole word, no cooldown) -> 1 response");
    }

    SECTION("a disabled trigger is marked") {
        entry.enabled = false;
        CHECK(describe(entry) == "`7` **420** (whole word, 30s, disabled) -> 1 response");
    }

    SECTION("several responses pluralise") {
        entry.responses.push_back({.text = "very nice", .weight = 1});
        CHECK(describe(entry) == "`7` **420** (whole word, 30s) -> 2 responses");
    }
}

TEST_CASE("the modal keeps fields it cannot read rather than resetting them", "[triggers]") {
    using latibot::commands::apply_form;
    using latibot::commands::form_fields;

    latibot::events::trigger entry{.id = 1,
                                   .guild_id = dpp::snowflake{1},
                                   .pattern = "420",
                                   .mode = latibot::events::match_mode::substring,
                                   .cooldown = 45s,
                                   .enabled = true,
                                   .responses = {{.text = "nice", .weight = 1}}};

    // Someone typing "thirty" into a box should not silently lose what was
    // there, which is the difference between an optional field and a reset;
    // nor should they think it changed, which is what the note is for.
    const auto applied = apply_form(entry, {.pattern = "69", .responses = "nice", .mode = "sideways", .cooldown = "thirty"});

    CHECK_FALSE(applied.refused.has_value());
    CHECK(entry.pattern == "69");
    CHECK(entry.mode == latibot::events::match_mode::substring);
    CHECK(entry.cooldown == 45s);
    CHECK(applied.note ==
          "\"sideways\" isn't word, anywhere or regex, so it still matches anywhere; "
          "\"thirty\" isn't a number of seconds from 0 to 86400, so the cooldown stayed 45s");
}

TEST_CASE("the modal refuses a regular expression that will not compile", "[triggers]") {
    using latibot::commands::apply_form;
    using latibot::events::match_mode;

    latibot::events::trigger entry{.pattern = "420", .mode = match_mode::whole_word};
    const auto applied = apply_form(entry, {.pattern = "(4", .responses = "nice", .mode = "regex", .cooldown = ""});
    REQUIRE(applied.refused.has_value());
    CHECK(applied.refused->starts_with("that pattern won't work: "));

    const auto fine = apply_form(entry, {.pattern = "4[0-9]{2}", .responses = "nice", .mode = "regex", .cooldown = ""});
    CHECK_FALSE(fine.refused.has_value());
    CHECK(entry.mode == match_mode::regex);
}

TEST_CASE("a regex pattern is listed as code, so markdown leaves it alone", "[triggers]") {
    latibot::events::trigger entry{.id = 4, .pattern = "*_hi_*", .mode = latibot::events::match_mode::regex};
    entry.responses = {{.text = "hello", .weight = 1}};
    CHECK(latibot::commands::describe(entry) == "`4` `*_hi_*` (regex, 30s) -> 1 response");
}

TEST_CASE("the modal reads the mode however the panel writes it", "[triggers]") {
    using latibot::commands::apply_form;
    using latibot::events::match_mode;

    // The panel's lines say "whole word"; the form's label says "word or
    // anywhere"; and a phone keyboard adds a capital and a space.
    for (const std::string_view typed : {"whole word", "Word ", " whole_word", "WHOLE-WORD"}) {
        latibot::events::trigger entry{.pattern = "420", .mode = match_mode::substring};
        const auto applied = apply_form(entry, {.pattern = "420", .responses = "nice", .mode = std::string(typed), .cooldown = ""});
        INFO(typed);
        CHECK(entry.mode == match_mode::whole_word);
        CHECK(applied.note.empty());
    }
    for (const std::string_view typed : {"anywhere", " Anywhere", "substring"}) {
        latibot::events::trigger entry{.pattern = "420", .mode = match_mode::whole_word};
        (void)apply_form(entry, {.pattern = "420", .responses = "nice", .mode = std::string(typed), .cooldown = ""});
        INFO(typed);
        CHECK(entry.mode == match_mode::substring);
    }
}

TEST_CASE("the modal applies the fields it can read", "[triggers]") {
    using latibot::commands::apply_form;

    latibot::events::trigger entry{.pattern = "420", .mode = latibot::events::match_mode::whole_word, .cooldown = 30s};

    const auto applied = apply_form(entry, {.pattern = "  69  ", .responses = "2 | nice\nvery nice", .mode = "anywhere", .cooldown = "0"});

    REQUIRE_FALSE(applied.refused.has_value());
    CHECK(applied.note.empty());
    CHECK(entry.pattern == "69");
    CHECK(entry.mode == latibot::events::match_mode::substring);
    CHECK(entry.cooldown == 0s);
    REQUIRE(entry.responses.size() == 2);
    CHECK(entry.responses[0].weight == 2);
}

TEST_CASE("the modal refuses a trigger that could not work", "[triggers]") {
    using latibot::commands::apply_form;

    latibot::events::trigger entry{.pattern = "420", .responses = {{.text = "nice", .weight = 1}}};

    SECTION("a blank pattern would match every message") {
        const auto applied = apply_form(entry, {.pattern = "   ", .responses = "nice"});
        REQUIRE(applied.refused.has_value());
        CHECK(entry.pattern == "420"); // unchanged
    }

    SECTION("no responses leaves nothing to say") {
        const auto applied = apply_form(entry, {.pattern = "69", .responses = "  \n \n"});
        REQUIRE(applied.refused.has_value());
        CHECK(entry.pattern == "420");
    }
}

TEST_CASE("the trigger modal fits inside Discord's limits", "[triggers]") {
    // Production caught this one instead of a test: a label of 50 characters
    // came back as "50035 Invalid Form Body ... data.components[1].label:
    // Must be between 1 and 45 in length", which is only visible once the
    // modal is actually opened against the API.
    using latibot::commands::trigger_form;

    const latibot::events::trigger existing{.id = 7, .pattern = "420", .cooldown = 30s, .responses = {{.text = "nice", .weight = 3}}};

    const std::array<const latibot::events::trigger*, 2> shapes{nullptr, &existing};
    for (const latibot::events::trigger* entry : shapes) {
        const auto form = trigger_form(0, entry);
        latibot::testing::check_modal_fits(form);
        CHECK_FALSE(form.components.empty());
    }
}

TEST_CASE("the trigger list shows one trigger a page, in full", "[triggers]") {
    latibot::db::database db{":memory:"};
    latibot::testing::create_schema(db);
    latibot::db::apply_schema(db, latibot::events::triggers_schema());
    latibot::events::trigger_store store(db);
    const dpp::snowflake guild{1000};
    for (int index = 0; index < 30; ++index) {
        store.add({.guild_id = guild,
                   .pattern = std::format("pattern {}", index),
                   .cooldown = 30s,
                   .enabled = true,
                   .responses = {{.text = "nice", .weight = 1}, {.text = std::format("reply {}", index), .weight = 3}}});
    }

    // First, middle and last, since paging clamps at either end; and past
    // the end, as a stale button from a longer list would ask.
    for (const int page : {0, 14, 29, 40}) {
        const auto list = latibot::commands::render_trigger_list(store, guild, page);
        latibot::testing::check_message_fits(list);
        const int shown = std::min(page, 29);
        CHECK(list.content.contains(std::format("Trigger {} of 30", shown + 1)));
        CHECK(list.content.contains(std::format("`pattern {}`", shown)));
        CHECK(list.content.contains(std::format("reply {}", shown)));
        // The weights, as each response's share.
        CHECK(list.content.contains("`25%` nice"));
        // A jump menu, and the paging row.
        CHECK(list.components.size() == 2);
    }

    CHECK(latibot::commands::render_trigger_list(store, dpp::snowflake{2000}, 0).components.empty());
}

TEST_CASE("a trigger's page names every property it has", "[triggers]") {
    using latibot::events::trigger;
    using latibot::events::trigger_condition;

    const trigger fixed{.id = 3,
                        .pattern = "4`20",
                        .cooldown = 0s,
                        .enabled = false,
                        .respond_to_bots = true,
                        .message_flags = dpp::m_suppress_embeds,
                        .reply = true,
                        .responses = {{.text = "nice", .weight = 1}}};
    const std::string card = latibot::commands::describe_card(fixed);
    CHECK(card.starts_with("### Trigger 3 · off"));
    CHECK(card.contains("`` 4`20 ``"));
    CHECK(card.contains("**Cooldown** none"));
    CHECK(card.contains("**State** off · answers bots"));
    CHECK(card.contains("**Posting** as a reply to the message · with notifications · link previews hidden"));
    // All as likely: no shares.
    CHECK(card.contains("\n- nice"));

    const std::vector<latibot::capabilities::persona_name> personas{{.id = 5, .name = "Claude", .enabled = true}};
    const trigger model{.id = 9, .pattern = "pizza", .cooldown = 300s, .prompt = "Defend it.", .chance = 0.25, .persona_id = 5};
    const std::string asks = latibot::commands::describe_card(model, personas);
    CHECK(asks.contains("**Answers with** the model, as Claude"));
    CHECK(asks.contains("**Chance** 25% of matches"));
    CHECK(asks.contains("through its webhook"));
    CHECK(asks.contains("> Defend it."));

    const trigger analysis{.id = 11,
                           .pattern = "latibot",
                           .question = "Is this message\ntalking to LatiBot?",
                           .condition = trigger_condition::text,
                           .builtin = "latibot-named"};
    const std::string checks = latibot::commands::describe_card(analysis);
    CHECK(checks.contains("once the check model says yes"));
    CHECK(checks.contains("> Is this message\n> talking to LatiBot?"));
    CHECK(checks.contains("Built in"));

    const trigger addressed{.id = 12, .condition = trigger_condition::addressed};
    CHECK(latibot::commands::describe_card(addressed).contains("**When** LatiBot is @mentioned or named first"));
}

TEST_CASE("a trigger's page cuts responses that will not fit, and says how many", "[triggers]") {
    latibot::events::trigger entry{.id = 4, .pattern = std::string(200, 'p'), .cooldown = 30s};
    for (int index = 0; index < 60; ++index) {
        entry.responses.push_back({.text = std::format("{} {}", index, std::string(80, 'r')), .weight = 1});
    }
    const std::string card = latibot::commands::describe_card(entry);
    CHECK(latibot::util::character_count(card) <= 1800);
    CHECK(card.contains("more; Edit shows them all"));

    // One response as long as the command takes still shows how it starts.
    latibot::events::trigger longest{.id = 5, .pattern = std::string(200, 'p'), .cooldown = 30s};
    longest.responses.push_back({.text = std::string(2000, 'x'), .weight = 1});
    const std::string cut = latibot::commands::describe_card(longest);
    CHECK(latibot::util::character_count(cut) <= 1800);
    CHECK(cut.contains("- xxxx"));
}

TEST_CASE("the id autocomplete names a trigger by its number, pattern and kind", "[triggers]") {
    using latibot::commands::id_choice_label;
    const latibot::events::trigger fixed{
        .id = 7, .pattern = "420", .cooldown = 30s, .responses = {{.text = "a", .weight = 1}, {.text = "b", .weight = 1}}};
    CHECK(id_choice_label(fixed) == "7 · 420 · whole word · 2 responses");

    const latibot::events::trigger off{.id = 12, .enabled = false, .condition = latibot::events::trigger_condition::addressed};
    CHECK(id_choice_label(off) == "12 · LatiBot addressed · the model · off");

    const latibot::events::trigger longest{.id = 8, .pattern = std::string(200, 'x'), .responses = {{.text = "a", .weight = 1}}};
    CHECK(latibot::util::character_count(id_choice_label(longest)) <= 100);
}

TEST_CASE("a trigger that answers bots says so when described", "[triggers]") {
    latibot::events::trigger entry{.id = 3, .pattern = "420", .cooldown = 30s, .responses = {{.text = "nice", .weight = 1}}};

    CHECK_FALSE(describe(entry).contains("answers bots"));

    entry.respond_to_bots = true;
    CHECK(describe(entry).contains("answers bots"));
}

TEST_CASE("a trigger says when its replies notify or hide previews", "[triggers]") {
    latibot::events::trigger entry{.id = 3, .pattern = "420", .cooldown = 30s, .responses = {{.text = "nice", .weight = 1}}};

    // Silent with previews is the default, and says nothing.
    CHECK(describe(entry) == "`3` **420** (whole word, 30s) -> 1 response");

    entry.message_flags = dpp::m_suppress_embeds;
    CHECK(describe(entry) == "`3` **420** (whole word, 30s, notifies, no previews) -> 1 response");
}

TEST_CASE("the panel offers to change how a trigger's replies are posted", "[triggers]") {
    latibot::db::database db{":memory:"};
    latibot::testing::create_schema(db);
    latibot::db::apply_schema(db, latibot::events::triggers_schema());
    latibot::events::trigger_store store(db);
    const dpp::snowflake guild{1000};
    const std::int64_t id =
        store.add({.guild_id = guild, .pattern = "420", .cooldown = 30s, .enabled = true, .responses = {{.text = "nice", .weight = 1}}});

    const auto labels_for = [&](std::string_view view, const dpp::message& panel) {
        std::vector<std::string> found;
        for (const dpp::component& row : panel.components) {
            for (const dpp::component& part : row.components) {
                const auto state = latibot::ui::decode(part.custom_id);
                if (state && state->view == view) {
                    CHECK(state->argument == std::to_string(id));
                    found.push_back(part.label);
                }
            }
        }
        return found;
    };

    const auto panel = latibot::commands::render_trigger_panel(store, guild, 0, id);
    latibot::testing::check_message_fits(panel);
    // The labels say what pressing does, from the trigger's current state.
    CHECK(labels_for(latibot::commands::trigger_silent_view, panel) == std::vector<std::string>{"Reply with notifications"});
    CHECK(labels_for(latibot::commands::trigger_previews_view, panel) == std::vector<std::string>{"Hide link previews"});

    auto entry = store.find(id, guild);
    entry->message_flags = dpp::m_suppress_embeds;
    store.update(*entry);
    const auto changed = latibot::commands::render_trigger_panel(store, guild, 0, id);
    CHECK(labels_for(latibot::commands::trigger_silent_view, changed) == std::vector<std::string>{"Reply silently"});
    CHECK(labels_for(latibot::commands::trigger_previews_view, changed) == std::vector<std::string>{"Show link previews"});

    // Confirming a delete is about the delete, nothing else.
    const auto confirming = latibot::commands::render_trigger_panel(store, guild, 0, id, /*confirming_delete=*/true);
    CHECK(labels_for(latibot::commands::trigger_silent_view, confirming).empty());
}

TEST_CASE("confirming a delete on the first or last page fits, and Cancel keeps the trigger picked", "[triggers]") {
    // Cancel once encoded the same state as ◀ on the first page and ▶ on
    // the last, and Discord refuses a message with a custom_id twice.
    latibot::db::database db{":memory:"};
    latibot::testing::create_schema(db);
    latibot::db::apply_schema(db, latibot::events::triggers_schema());
    latibot::events::trigger_store store(db);
    const dpp::snowflake guild{1000};

    std::vector<std::int64_t> ids;
    for (std::size_t index = 0; index <= latibot::commands::triggers_per_page; ++index) {
        ids.push_back(store.add({.guild_id = guild,
                                 .pattern = std::format("pattern {}", index),
                                 .cooldown = 30s,
                                 .enabled = true,
                                 .responses = {{.text = "nice", .weight = 1}}}));
    }

    for (const auto& [page, id] : {std::pair{0, ids.front()}, std::pair{1, ids.back()}}) {
        INFO("page " << page);
        const auto confirming = latibot::commands::render_trigger_panel(store, guild, page, id, /*confirming_delete=*/true);
        latibot::testing::check_message_fits(confirming);

        const dpp::component* cancel_button = nullptr;
        for (const dpp::component& row : confirming.components) {
            for (const dpp::component& part : row.components) {
                if (part.label == "Cancel") cancel_button = &part;
            }
        }
        REQUIRE(cancel_button != nullptr);
        const auto cancel = latibot::ui::decode(cancel_button->custom_id);
        REQUIRE(cancel.has_value());
        CHECK(cancel->view == latibot::commands::trigger_panel_view);
        CHECK(cancel->argument == std::to_string(id));
    }
}

TEST_CASE("the longest pattern the command takes still fits the panel", "[triggers]") {
    // /trigger add takes 200 characters and a menu option's label only 100.
    // One label too long and Discord refuses the whole panel, for everybody.
    latibot::db::database db{":memory:"};
    latibot::testing::create_schema(db);
    latibot::db::apply_schema(db, latibot::events::triggers_schema());
    latibot::events::trigger_store store(db);
    const dpp::snowflake guild{1000};

    std::string accented;
    for (int index = 0; index < 200; ++index) {
        accented += "é";
    }
    for (const std::string& pattern : {std::string(200, 'a'), accented}) {
        store.add({.guild_id = guild, .pattern = pattern, .cooldown = 30s, .enabled = true, .responses = {{.text = "nice", .weight = 1}}});
    }

    const auto panel = latibot::commands::render_trigger_panel(store, guild, 0);
    latibot::testing::check_message_fits(panel);

    // The list above the menu still shows the pattern in full.
    CHECK(panel.content.contains(std::string(200, 'a')));
}

TEST_CASE("a full page of the longest patterns still fits the panel and the list", "[triggers]") {
    // Eight lines of 200-character patterns pass 2000 characters, and one
    // message too long and Discord refuses it, for everybody.
    latibot::db::database db{":memory:"};
    latibot::testing::create_schema(db);
    latibot::db::apply_schema(db, latibot::events::triggers_schema());
    latibot::events::trigger_store store(db);
    const dpp::snowflake guild{1000};

    for (std::size_t index = 0; index < latibot::commands::triggers_per_page; ++index) {
        store.add({.guild_id = guild,
                   .pattern = std::string(200, static_cast<char>('a' + index)),
                   .cooldown = 30s,
                   .enabled = true,
                   .responses = {{.text = "nice", .weight = 1}}});
    }

    const std::int64_t first = store.for_guild(guild).front().id;
    const std::string note(300, 'n');
    latibot::testing::check_message_fits(latibot::commands::render_trigger_panel(store, guild, 0, first, false, note));
    latibot::testing::check_message_fits(latibot::commands::render_trigger_list(store, guild, 0));
}

TEST_CASE("the trigger modal takes no more than the command does", "[triggers]") {
    const latibot::events::trigger existing{.id = 7, .pattern = "420", .cooldown = 30s, .responses = {{.text = "nice", .weight = 1}}};
    const auto form = latibot::commands::trigger_form(0, &existing);

    const auto max_length_of = [&](std::string_view id) -> std::optional<std::int32_t> {
        for (const auto& row : form.components) {
            for (const dpp::component& input : row) {
                if (input.custom_id == id) return input.max_length;
            }
        }
        return std::nullopt;
    };

    CHECK(max_length_of("pattern") == 200);
    CHECK(max_length_of("responses") == 2000);
}

TEST_CASE("each panel toggle flips one thing and names it for the log", "[triggers]") {
    using latibot::commands::toggle_for;
    // Each toggle changes it, through a pointer to function the check cannot
    // follow.
    // NOLINTNEXTLINE(misc-const-correctness)
    latibot::events::trigger entry{.id = 3, .pattern = "420", .cooldown = 30s, .responses = {{.text = "nice", .weight = 1}}};

    CHECK(toggle_for(latibot::commands::trigger_silent_view)(entry) == "set to reply with notifications");
    CHECK(entry.message_flags == 0);
    CHECK(toggle_for(latibot::commands::trigger_previews_view)(entry) == "set to hide link previews");
    CHECK(entry.message_flags == dpp::m_suppress_embeds);
    CHECK(toggle_for(latibot::commands::trigger_toggle_view)(entry) == "disabled");
    CHECK_FALSE(entry.enabled);
    CHECK(toggle_for(latibot::commands::trigger_bots_view)(entry) == "set to answer bots");
    CHECK(entry.respond_to_bots);

    CHECK(toggle_for(latibot::commands::trigger_edit_view) == nullptr);
}

TEST_CASE("the trigger command passes the registry's checks, and its panel is private", "[triggers]") {
    // The checks registry::add makes of every command, for this one
    // (docs/modules/Module_Plan_Final.md §10).
    latibot::db::database db{":memory:"};
    latibot::events::trigger_store store(db);

    latibot::commands::registry commands;
    CHECK_NOTHROW(commands.add(std::make_unique<latibot::commands::trigger_command>(store)));

    const latibot::commands::trigger_command trigger(store);
    CHECK(trigger.info().responses_for("panel").result == dpp::m_ephemeral);
}

TEST_CASE("a model trigger's line shows its chance, who answers it, and its whole prompt", "[triggers]") {
    const std::string prompt(300, 'p');
    latibot::events::trigger entry{.id = 9,
                                   .pattern = "pizza",
                                   .mode = latibot::events::match_mode::whole_word,
                                   .cooldown = 300s,
                                   .enabled = true,
                                   .reply = true,
                                   .prompt = prompt,
                                   .chance = 0.25,
                                   .persona_id = 0};
    CHECK(describe(entry) == std::format("`9` **pizza** (whole word, 300s, 25%, replies) -> asks the model: {}", prompt));

    const std::vector<latibot::capabilities::persona_name> personas{{.id = 7, .name = "Claude", .enabled = true}};
    entry.persona_id = 7;
    CHECK(describe(entry, personas).starts_with("`9` **pizza** (whole word, 300s, 25%, as Claude) -> asks the model: "));
    entry.persona_id = 8;
    CHECK(describe(entry, personas).contains("as a persona that is gone"));
}

TEST_CASE("add and edit answer with every response, cut at Discord's limit", "[triggers]") {
    latibot::events::trigger entry{.id = 2, .pattern = "420", .cooldown = 30s, .enabled = true, .reply = true};
    entry.responses = {{.text = "nice", .weight = 1}, {.text = "very nice", .weight = 3}};
    CHECK(latibot::commands::describe_in_full("added", entry) ==
          "added `2` **420** (whole word, 30s, replies) -> 2 responses:\n- nice\n- 3 | very nice");

    entry.responses = {{.text = std::string(3000, 'x'), .weight = 1}};
    CHECK(latibot::util::character_count(latibot::commands::describe_in_full("added", entry)) <= 2000);
}

TEST_CASE("the modal reads a model trigger's prompt and chance, and keeps a chance it cannot read", "[triggers]") {
    using latibot::commands::apply_form;

    latibot::events::trigger entry{.pattern = "pizza", .cooldown = 300s, .prompt = "Defend it.", .chance = 0.5};
    const auto applied = apply_form(entry, {.pattern = "pizza",
                                            .responses = "",
                                            .mode = "anywhere",
                                            .cooldown = "60",
                                            .prompt = "Mock it.",
                                            .chance = "lots",
                                            .kind = latibot::events::trigger_kind::model});
    REQUIRE_FALSE(applied.refused.has_value());
    CHECK(entry.prompt == "Mock it.");
    CHECK(entry.chance == 0.5);
    CHECK(entry.cooldown == 60s);
    CHECK(applied.note == "\"lots\" isn't a percent from 1 to 100, so the chance stayed 50%");

    CHECK(apply_form(entry, {.pattern = "pizza", .prompt = "Mock it.", .chance = "25", .kind = latibot::events::trigger_kind::model})
              .note.empty());
    CHECK(entry.chance == 0.25);
    CHECK(apply_form(entry, {.pattern = "pizza", .prompt = std::string(501, 'x'), .kind = latibot::events::trigger_kind::model})
              .refused.has_value());
}

TEST_CASE("the model trigger's form fits a modal and is filled with the trigger as it is", "[triggers]") {
    const latibot::events::trigger entry{.id = 12,
                                         .pattern = "pizza",
                                         .mode = latibot::events::match_mode::regex,
                                         .cooldown = 90s,
                                         .prompt = std::string(500, 'x'),
                                         .chance = 0.25};
    const auto form =
        latibot::commands::trigger_form(0, &entry, latibot::events::trigger_kind::model, latibot::commands::trigger_command_form_view);
    latibot::testing::check_modal_fits(form);
    CHECK(form.custom_id.starts_with("trigcmdform:"));
    REQUIRE(form.components.size() == 5);

    std::map<std::string, std::string, std::less<>> filled;
    for (const auto& row : form.components) {
        filled.emplace(row[0].custom_id, std::get<std::string>(row[0].value));
    }
    CHECK(filled["pattern"] == "pizza");
    CHECK(filled["prompt"] == entry.prompt);
    CHECK(filled["mode"] == "regex");
    CHECK(filled["chance"] == "25");
    CHECK(filled["cooldown"] == "90");

    const auto fixed = latibot::commands::trigger_form(0, nullptr, latibot::events::trigger_kind::responses);
    CHECK(fixed.components.size() == 4);
    const auto for_model = latibot::commands::trigger_form(0, nullptr, latibot::events::trigger_kind::model);
    latibot::testing::check_modal_fits(for_model);
    CHECK(for_model.components.size() == 5);
}
