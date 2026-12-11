#include "idea_command.hpp"

#include "core/commands/options.hpp"
#include "core/ports/clock.hpp"
#include "core/ui/interaction.hpp"
#include "core/util/log.hpp"
#include "core/util/text.hpp"

#include <dpp/cache.h>
#include <dpp/cluster.h>
#include <dpp/dispatcher.h>
#include <dpp/guild.h>
#include <dpp/permissions.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <ranges>
#include <utility>

namespace latibot::commands {
namespace {

/// Discord's ceilings: a message's text, an autocomplete choice's name, and
/// how many choices it shows.
constexpr std::size_t message_limit = 2000;
constexpr std::size_t choice_name_limit = 100;
constexpr std::size_t choice_limit = 25;

/// How much of an idea a line of the list shows.
constexpr std::size_t line_text_limit = 120;

/// What `/idea` writes down as who suggested it: their name here, as
/// everybody sees it.
auto display_name(const dpp::slashcommand_t& event) -> std::string {
    std::string name = event.command.member.get_nickname();
    const dpp::user& who = event.command.get_issuing_user();
    if (name.empty()) name = who.global_name;
    if (name.empty()) name = who.username;
    return name;
}

/// "what still needs doing", "open", …: what a list's heading calls its filter.
auto filter_heading(events::idea_filter filter) -> std::string_view {
    switch (filter) {
    case events::idea_filter::active:
        return "open and planned";
    case events::idea_filter::all:
        return "all";
    default:
        return to_string(filter);
    }
}

/// Whether a list under `filter` holds more than one status, and so has to
/// say which each idea has.
auto mixes_statuses(events::idea_filter filter) -> bool {
    return filter == events::idea_filter::active || filter == events::idea_filter::all;
}

/// "4 open · 2 planned · 7 done", leaving out the statuses with none.
auto describe_counts(const events::idea_counts& counts) -> std::string {
    std::string described;
    for (std::size_t at = 0; at < events::every_idea_status.size(); ++at) {
        if (counts.at(at) == 0) continue;
        if (!described.empty()) described += " · ";
        described += std::format("{} {}", counts.at(at), to_string(events::every_idea_status.at(at)));
    }
    return described;
}

/// A date as Discord shows it to each reader, in their own timezone.
auto discord_date(std::chrono::sys_seconds when, char style) -> std::string {
    return std::format("<t:{}:{}>", when.time_since_epoch().count(), style);
}

/// Text with every line quoted, so it reads as somebody else's words.
auto as_quote(std::string_view text) -> std::string {
    std::string out;
    for (const std::string_view line : util::lines(text)) {
        out += "> ";
        out += line;
        out.push_back('\n');
    }
    return out;
}

} // namespace

auto parse_idea_id(std::string_view typed) -> std::optional<std::int64_t> {
    std::string_view digits = util::trim(typed);
    if (digits.starts_with('#')) digits.remove_prefix(1);
    std::int64_t id = 0;
    const auto [stop, error] = std::from_chars(digits.data(), digits.data() + digits.size(), id);
    if (error != std::errc{} || stop != digits.data() + digits.size() || id <= 0) return std::nullopt;
    return id;
}

auto describe_idea_line(const events::idea& shown, bool with_status) -> std::string {
    std::string line = std::format("`#{}`", shown.id);
    if (with_status) line += std::format(" *{}*", to_string(shown.status));
    // Its first line, as plain text: a cut can land inside markdown, and an
    // idea is somebody else's words.
    const std::vector<std::string_view> lines = util::lines(util::trim(shown.text));
    std::string text = util::plain_text(util::truncate(lines.empty() ? std::string_view{} : lines.front(), line_text_limit));
    if (lines.size() > 1 && !text.ends_with("…")) text += " …";
    line += std::format(" {} — <@{}> {}", text, shown.author_id.str(), discord_date(shown.created_at, 'd'));
    if (!shown.note.empty()) line += " 📝";
    return line;
}

auto render_idea_list(std::span<const events::idea> ideas, const events::idea_counts& counts, events::idea_filter filter, int page)
    -> dpp::message {
    const int current = ui::clamp_page(page, ideas.size(), ideas_per_page);
    const ui::page_range window = ui::range_for(current, ideas.size(), ideas_per_page);

    std::string heading = std::format("**Ideas: {}**", filter_heading(filter));
    if (const std::string counted = describe_counts(counts); !counted.empty()) heading += std::format("\n-# {} in all", counted);
    heading += "\n";

    std::string body;
    if (ideas.empty()) {
        body = counts == events::idea_counts{} ? "\nNobody has suggested anything yet. Anybody can, with `/idea`."
                                               : "\nNone here. `/ideas list` with a status shows the others.";
    } else {
        std::vector<std::string> lines;
        for (std::size_t index = window.begin; index < window.end; ++index) {
            lines.push_back(describe_idea_line(ideas[index], mixes_statuses(filter)));
        }
        const std::string footer =
            std::format("\n-# {} · `/ideas show` for the whole of one", ui::page_label(current, ideas.size(), ideas_per_page));
        body = util::fit_lines(lines, message_limit - heading.size() - footer.size() - 20) + footer;
    }

    dpp::message reply(heading + body);
    // Mentions show who suggested each without pinging any of them.
    reply.set_allowed_mentions();

    const auto row = ui::controls({.view = std::string(ideas_list_view), .page = current, .argument = std::string(to_string(filter))},
                                  ideas.size(), ideas_per_page);
    if (row) reply.add_component(*row);
    return reply;
}

auto render_idea(const events::idea& shown) -> std::string {
    std::string body = std::format("**Idea #{}** · {}\n", shown.id, to_string(shown.status));
    body += as_quote(shown.text);
    body += std::format("from <@{}> ({}), {}\n", shown.author_id.str(), util::plain_text(shown.author_name),
                        discord_date(shown.created_at, 'f'));
    if (!shown.note.empty()) body += std::format("\n**Note:** {}\n", shown.note);
    if (shown.updated_at != shown.created_at) body += std::format("-# changed {}\n", discord_date(shown.updated_at, 'R'));
    return util::truncate(body, message_limit);
}

auto export_ideas(std::span<const events::idea> ideas, events::idea_filter filter, std::string_view server, std::chrono::sys_seconds now)
    -> std::string {
    const auto date = [](std::chrono::sys_seconds when) { return std::format("{:%F}", std::chrono::floor<std::chrono::days>(when)); };

    std::string out = std::format("# Ideas for LatiBot: {}\n\nFrom {}, exported {}. {} idea{}.\n", filter_heading(filter), server,
                                  date(now), ideas.size(), ideas.size() == 1 ? "" : "s");
    for (const events::idea& each : ideas) {
        out += std::format("\n## #{} ({})\n\n", each.id, to_string(each.status));
        out += util::trim(each.text);
        out += std::format("\n\nSuggested by {}, {}.\n", each.author_name, date(each.created_at));
        if (!each.note.empty()) out += std::format("\nNote: {}\n", each.note);
    }
    return out;
}

auto idea_choices(std::span<const events::idea> ideas, std::string_view typed) -> std::vector<dpp::command_option_choice> {
    std::string wanted = util::to_lower(util::trim(typed));
    if (wanted.starts_with('#')) wanted.erase(0, 1);

    std::vector<const events::idea*> by_number;
    std::vector<const events::idea*> by_text;
    for (const events::idea& each : ideas | std::views::reverse) {
        if (wanted.empty() || std::to_string(each.id).starts_with(wanted)) {
            by_number.push_back(&each);
        } else if (util::to_lower(each.text).contains(wanted)) {
            by_text.push_back(&each);
        }
    }
    by_number.insert(by_number.end(), by_text.begin(), by_text.end());

    std::vector<dpp::command_option_choice> choices;
    for (const events::idea* each : by_number) {
        if (choices.size() == choice_limit) break;
        std::string flat = each->text;
        std::ranges::replace(flat, '\n', ' ');
        const std::string label =
            util::truncate(std::format("#{} ({}) {}", each->id, to_string(each->status), util::trim(flat)), choice_name_limit);
        choices.emplace_back(label, std::to_string(each->id));
    }
    return choices;
}

// --------------------------------------------------------------------------

idea_command::idea_command(events::idea_store& store, ports::clock& clock)
    : info_{.name = "idea",
            .description = "Suggest something for LatiBot to do.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = std::nullopt,
            .guild_only = true,
            .responses = {.result = dpp::m_ephemeral, .refusal = dpp::m_ephemeral, .post = 0},
            .subcommand_responses = {}},
      store_(&store),
      clock_(&clock) {}

auto idea_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);
    payload.add_option(dpp::command_option(dpp::co_string, "idea", "What should LatiBot do, or do differently?", true)
                           .set_min_length(1)
                           .set_max_length(static_cast<std::int64_t>(events::idea_length_limit)));
    return payload;
}

auto idea_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const std::string text(util::trim(string_option(event, "idea")));
    if (text.empty()) {
        co_await event.co_reply(refusal(event, "what's the idea? `/idea` needs some words"));
        co_return;
    }

    const dpp::user& who = event.command.get_issuing_user();
    const events::idea suggested{.id = 0,
                                 .guild_id = event.command.guild_id,
                                 .author_id = who.id,
                                 .author_name = display_name(event),
                                 .text = text,
                                 .status = events::idea_status::open,
                                 .note = {},
                                 .created_at = std::chrono::floor<std::chrono::seconds>(clock_->now()),
                                 .updated_at = {}};
    const std::int64_t id = store_->add(suggested);
    util::log().info("idea {} suggested in guild {} by {}", id, event.command.guild_id, describe_user(who));

    co_await event.co_reply(result(event, std::format("thanks, that's idea #{}. The admins will look it over.", id)));
}

// --------------------------------------------------------------------------

ideas_command::ideas_command(events::idea_store& store, ports::clock& clock)
    : info_{.name = "ideas",
            .description = "Read and sort the ideas people have suggested with /idea.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = dpp::permission(dpp::p_manage_guild),
            .guild_only = true,
            .responses = {.result = dpp::m_ephemeral, .refusal = dpp::m_ephemeral, .post = 0},
            .subcommand_responses = {}},
      store_(&store),
      clock_(&clock) {}

auto ideas_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);

    const auto which = [] {
        return dpp::command_option(dpp::co_string, "idea", "Which idea. Type its number or some of its words.", true)
            .set_auto_complete(true);
    };
    const auto filter = [](std::string_view description) {
        dpp::command_option made(dpp::co_string, "status", std::string(description), false);
        for (const events::idea_filter each : events::every_idea_filter) {
            made.add_choice(dpp::command_option_choice(std::string(to_string(each)), std::string(to_string(each))));
        }
        return made;
    };
    const auto note = [] {
        return dpp::command_option(dpp::co_string, "note", std::format("Your note on it; {} clears it.", clear_note), false)
            .set_max_length(static_cast<std::int64_t>(events::idea_note_length_limit));
    };

    dpp::command_option list(dpp::co_sub_command, "list", "Show the ideas, open and planned unless you pick a status.");
    list.add_option(filter("Which to show. Open and planned unless you pick."));

    dpp::command_option show(dpp::co_sub_command, "show", "Show one idea in full.");
    show.add_option(which());

    dpp::command_option mark(dpp::co_sub_command, "mark", "Say where an idea stands: open, planned, done or declined.");
    mark.add_option(which());
    dpp::command_option status(dpp::co_string, "status", "Where it stands.", true);
    for (const events::idea_status each : events::every_idea_status) {
        status.add_choice(dpp::command_option_choice(std::string(to_string(each)), std::string(to_string(each))));
    }
    mark.add_option(status);
    mark.add_option(note());

    dpp::command_option edit(dpp::co_sub_command, "edit", "Reword an idea, or change your note on it.");
    edit.add_option(which());
    edit.add_option(dpp::command_option(dpp::co_string, "text", "Its new wording.", false)
                        .set_max_length(static_cast<std::int64_t>(events::idea_length_limit)));
    edit.add_option(note());

    dpp::command_option remove(dpp::co_sub_command, "remove", "Delete an idea for good. Declining keeps it.");
    remove.add_option(which());

    dpp::command_option export_ideas(dpp::co_sub_command, "export", "Get the ideas as a Markdown file.");
    export_ideas.add_option(filter("Which to put in. Open and planned unless you pick."));

    payload.add_option(list);
    payload.add_option(show);
    payload.add_option(mark);
    payload.add_option(edit);
    payload.add_option(remove);
    payload.add_option(export_ideas);
    return payload;
}

auto ideas_command::autocomplete(const dpp::autocomplete_t& event) const -> void {
    const dpp::command_option* focused = focused_option(event.options);
    if (focused == nullptr || focused->name != "idea" || event.owner == nullptr) return;

    const auto* typed = std::get_if<std::string>(&focused->value);
    dpp::interaction_response reply(dpp::ir_autocomplete_reply);
    for (dpp::command_option_choice& choice : idea_choices(store_->list(event.command.guild_id, events::idea_filter::all),
                                                           typed == nullptr ? std::string_view{} : std::string_view(*typed))) {
        reply.add_autocomplete_choice(std::move(choice));
    }
    event.owner->interaction_response_create(event.command.id, event.command.token, reply);
}

auto ideas_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const std::string action = subcommand_path(event.command.get_command_interaction());

    if (action == "list") {
        co_await this->list(event);
    } else if (action == "show") {
        co_await this->show(event);
    } else if (action == "mark") {
        co_await this->mark(event);
    } else if (action == "edit") {
        co_await this->edit(event);
    } else if (action == "remove") {
        co_await this->remove(event);
    } else if (action == "export") {
        co_await this->export_file(event);
    } else {
        co_await event.co_reply(refusal(event, "i don't know that subcommand"));
    }
}

auto ideas_command::named(const dpp::slashcommand_t& event) const -> lookup {
    const std::string typed = string_option(event, "idea");
    const auto id = parse_idea_id(typed);
    if (!id) return {.found = std::nullopt, .problem = "which idea? pick one from the list as you type, or give its number"};

    auto found = store_->find(*id, event.command.guild_id);
    if (!found) return {.found = std::nullopt, .problem = std::format("there is no idea #{} here", *id)};
    return {.found = std::move(found), .problem = {}};
}

auto ideas_command::list(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const events::idea_filter filter = events::parse_idea_filter(string_option(event, "status")).value_or(events::idea_filter::active);
    const dpp::snowflake guild = event.command.guild_id;
    co_await event.co_reply(result(event, render_idea_list(store_->list(guild, filter), store_->counts(guild), filter, 0)));
}

auto ideas_command::show(const dpp::slashcommand_t& event) -> dpp::task<void> {
    auto [found, problem] = named(event);
    if (!found) {
        co_await event.co_reply(refusal(event, problem));
        co_return;
    }
    dpp::message reply(render_idea(*found));
    reply.set_allowed_mentions();
    co_await event.co_reply(result(event, std::move(reply)));
}

auto ideas_command::mark(const dpp::slashcommand_t& event) -> dpp::task<void> {
    auto [found, problem] = named(event);
    if (!found) {
        co_await event.co_reply(refusal(event, problem));
        co_return;
    }
    const auto status = events::parse_idea_status(string_option(event, "status"));
    if (!status) {
        co_await event.co_reply(refusal(event, "where does it stand? open, planned, done or declined"));
        co_return;
    }

    found->status = *status;
    if (const std::string note(util::trim(string_option(event, "note"))); !note.empty()) found->note = note == clear_note ? "" : note;
    store_->update(*found, std::chrono::floor<std::chrono::seconds>(clock_->now()));
    util::log().info("idea {} marked {} in guild {} by {}", found->id, to_string(*status), event.command.guild_id,
                     describe_user(event.command.get_issuing_user()));

    co_await event.co_reply(result(event, std::format("idea #{} is {}", found->id, to_string(*status))));
}

auto ideas_command::edit(const dpp::slashcommand_t& event) -> dpp::task<void> {
    auto [found, problem] = named(event);
    if (!found) {
        co_await event.co_reply(refusal(event, problem));
        co_return;
    }
    const std::string text(util::trim(string_option(event, "text")));
    const std::string note(util::trim(string_option(event, "note")));
    if (text.empty() && note.empty()) {
        co_await event.co_reply(
            refusal(event, std::format("change what? give it new `text`, or a `note` ({} clears the note)", clear_note)));
        co_return;
    }

    if (!text.empty()) found->text = text;
    if (!note.empty()) found->note = note == clear_note ? "" : note;
    store_->update(*found, std::chrono::floor<std::chrono::seconds>(clock_->now()));
    util::log().info("idea {} edited in guild {} by {}", found->id, event.command.guild_id,
                     describe_user(event.command.get_issuing_user()));

    dpp::message reply(std::format("ok, idea #{} now reads:\n\n{}", found->id, render_idea(*found)));
    reply.content = util::truncate(reply.content, message_limit);
    reply.set_allowed_mentions();
    co_await event.co_reply(result(event, std::move(reply)));
}

auto ideas_command::remove(const dpp::slashcommand_t& event) -> dpp::task<void> {
    auto [found, problem] = named(event);
    if (!found) {
        co_await event.co_reply(refusal(event, problem));
        co_return;
    }

    store_->remove(found->id, event.command.guild_id);
    util::log().info("idea {} removed from guild {} by {}: {}", found->id, event.command.guild_id,
                     describe_user(event.command.get_issuing_user()), util::truncate(found->text, 200));

    co_await event.co_reply(result(event, std::format("gone: idea #{}", found->id)));
}

auto ideas_command::export_file(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const events::idea_filter filter = events::parse_idea_filter(string_option(event, "status")).value_or(events::idea_filter::active);
    const dpp::snowflake guild_id = event.command.guild_id;
    const std::vector<events::idea> ideas = store_->list(guild_id, filter);
    if (ideas.empty()) {
        co_await event.co_reply(refusal(event, std::format("there are no {} ideas to export", filter_heading(filter))));
        co_return;
    }

    std::string server = guild_id.str();
    if (const dpp::guild* guild = dpp::find_guild(guild_id); guild != nullptr && !guild->name.empty()) server = guild->name;

    dpp::message reply(std::format("{} idea{}, {}", ideas.size(), ideas.size() == 1 ? "" : "s", filter_heading(filter)));
    reply.add_file(std::format("ideas-{}.md", to_string(filter)),
                   export_ideas(ideas, filter, server, std::chrono::floor<std::chrono::seconds>(clock_->now())), "text/markdown");
    co_await event.co_reply(result(event, std::move(reply)));
}

// --------------------------------------------------------------------------

auto ideas_panel::on_component(const dpp::interaction_create_t& event, const ui::page_state& state, const std::string& /*chosen*/) -> bool {
    if (state.view != ideas_list_view) return false;
    const events::idea_filter filter = events::parse_idea_filter(state.argument).value_or(events::idea_filter::active);
    const dpp::snowflake guild = event.command.guild_id;
    ui::update_panel(event, render_idea_list(store_->list(guild, filter), store_->counts(guild), filter, state.page));
    return true;
}

} // namespace latibot::commands
