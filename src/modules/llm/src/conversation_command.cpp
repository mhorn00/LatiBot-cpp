// `/llm conversation list | view | end`: the conversations conversation mode
// has open, what the model was given in one, and ending one by hand
// (src/modules/llm/docs/Language_Model.md §2.10).

#include "conversation.hpp"
#include "core/commands/options.hpp"
#include "core/config/guild_settings.hpp"
#include "core/ui/interaction.hpp"
#include "core/util/log.hpp"
#include "core/util/text.hpp"
#include "llm_command.hpp"
#include "personas.hpp"
#include "prompt.hpp"
#include "settings.hpp"

#include <dpp/cache.h>
#include <dpp/cluster.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <string>
#include <vector>

namespace latibot::commands {
namespace {

/// Discord's limit on a message, and on an autocomplete choice's name.
constexpr std::size_t message_limit = 2000;
constexpr std::size_t choice_limit = 100;

/// How much of the transcript, and of the answer, the message shows; the
/// rest is in the attachment.
constexpr std::size_t transcript_shown = 900;
constexpr std::size_t answer_shown = 300;

auto manages_server(const dpp::interaction_create_t& event) -> bool {
    return invoker_permissions(event).can(dpp::p_manage_guild);
}

/// A Discord timestamp, which every reader sees in their own time zone:
/// "5 minutes ago", "in 4 minutes".
auto relative(std::chrono::sys_seconds at) -> std::string {
    return std::format("<t:{}:R>", at.time_since_epoch().count());
}

/// The last `limit` characters of `text`, starting with "…" when anything
/// was cut, and never in the middle of a character.
auto tail(std::string_view text, std::size_t limit) -> std::string {
    if (limit == 0) return {};
    if (util::character_count(text) <= limit) return std::string(text);
    std::size_t kept = 0;
    std::size_t start = text.size();
    while (start > 0 && kept < limit - 1) {
        --start;
        // A UTF-8 continuation byte is part of the character before it.
        if ((static_cast<unsigned char>(text[start]) & 0xC0U) != 0x80U) ++kept;
    }
    return "…" + std::string(text.substr(start));
}

/// Text for a code block: a fence inside it would end the block early.
auto fenced(std::string_view text) -> std::string {
    std::string safe(text);
    for (std::size_t at = safe.find("```"); at != std::string::npos; at = safe.find("```", at + 2)) {
        safe.insert(at + 1, "​");
    }
    return std::format("```\n{}\n```", safe);
}

/// A channel by name, from the cache, for the autocomplete, which cannot
/// show a mention; its id when the cache has not got it.
auto channel_name(dpp::snowflake channel) -> std::string {
    if (const dpp::channel* found = dpp::find_channel(channel); found != nullptr && !found->name.empty()) return "#" + found->name;
    return std::format("channel {}", channel);
}

auto speaker_of(std::int64_t persona, const std::map<std::int64_t, std::string>& speakers) -> std::string {
    if (persona == 0) return std::string(llm::model_name);
    const auto found = speakers.find(persona);
    return found == speakers.end() ? std::format("persona {}", persona) : found->second;
}

auto persona_names(const llm::persona_store* personas, dpp::snowflake guild) -> std::map<std::int64_t, std::string> {
    std::map<std::int64_t, std::string> names;
    if (personas == nullptr) return names;
    for (const llm::persona& each : personas->for_guild(guild)) {
        names.emplace(each.id, each.name);
    }
    return names;
}

auto button(dpp::component_style style, std::string_view label, const std::string& id) -> dpp::component {
    return dpp::component().set_type(dpp::cot_button).set_style(style).set_label(std::string(label)).set_id(id);
}

} // namespace

auto session_key(dpp::snowflake channel, std::int64_t persona) -> std::string {
    return std::format("{}:{}", channel, persona);
}

auto parse_session_key(std::string_view key) -> std::optional<std::pair<dpp::snowflake, std::int64_t>> {
    const std::size_t colon = key.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    const auto channel = util::parse_snowflake(key.substr(0, colon));
    const std::string_view rest = key.substr(colon + 1);
    std::int64_t persona = 0;
    const auto [stop, error] = std::from_chars(rest.data(), rest.data() + rest.size(), persona);
    if (!channel || error != std::errc{} || stop != rest.data() + rest.size() || persona < 0) return std::nullopt;
    return std::pair{*channel, persona};
}

auto render_conversations(std::span<const llm::conversation_info> open, const std::map<std::int64_t, std::string>& speakers,
                          const llm::conversation_rules& rules) -> std::string {
    if (!rules.enabled) return "Conversation mode is off here, so no conversation is open. `/llm conversation on` turns it on.";
    if (open.empty())
        return "No conversation is open here right now. One opens when LatiBot or a persona answers someone who addressed it.";

    std::vector<std::string> lines;
    for (const llm::conversation_info& each : open) {
        lines.push_back(std::format("- **{}** in <#{}>: started {}, last replied {}, closes {}; joined in {} of {} times",
                                    speaker_of(each.persona, speakers), each.channel, relative(each.started), relative(each.last_reply),
                                    relative(each.closes), each.unprompted, rules.replies));
    }
    const std::string heading = std::format("**Open conversations** ({})\n", open.size());
    const std::string footer = "-# `/llm conversation view` shows what the model was given in one, and `end` ends one.";
    return heading + util::fit_lines(lines, message_limit - heading.size() - footer.size() - 10) + footer;
}

auto render_conversation(const llm::conversation_info& open, std::string_view speaker, const llm::conversation_rules& rules)
    -> dpp::message {
    std::string body = std::format("### {}'s conversation in <#{}>\n", speaker, open.channel);
    body += std::format("Started {} · last replied {} · closes {} unless it replies again\n", relative(open.started),
                        relative(open.last_reply), relative(open.closes));
    body += std::format("Joined in unprompted {} of the {} times it may\n", open.unprompted, rules.replies);

    dpp::message message;
    if (!open.latest) {
        body += "-# What it was given is not kept from before the bot last started; it will be after its next answer here.";
    } else {
        const llm::conversation_snapshot& sent = *open.latest;
        const std::string tools = sent.tools_run.empty() ? std::string{} : std::format(" · ran {}", sent.tools_run.size());
        body += std::format("**Last answered** https://discord.com/channels/{}/{}/{} ({}) with `{}`, {} · read {} earlier message{}{}\n",
                            open.guild, open.channel, sent.message_id, llm::to_string(sent.how), sent.model, relative(sent.at),
                            sent.earlier_messages, sent.earlier_messages == 1 ? "" : "s", tools);
        body += "**What it read**, as the model sees it, everyone an alias:\n";
        body += fenced(tail(sent.transcript, transcript_shown));
        body += "\n**What it wrote**\n";
        body += fenced(tail(util::is_blank(sent.answer) ? std::string_view("(nothing)") : std::string_view(sent.answer), answer_shown));
        body += "\n-# The whole request is attached: its instructions, memories, transcript and answer.";
        message.add_file(std::format("conversation-{}-{}.txt", open.channel, open.persona), conversation_file(open, speaker), "text/plain");
    }
    message.set_content(util::truncate(body, message_limit));

    const std::string key = session_key(open.channel, open.persona);
    const auto refresh = ui::encode({.view = std::string(llm_conversation_view), .page = 0, .argument = key});
    const auto end = ui::encode({.view = std::string(llm_conversation_end_view), .page = 0, .argument = key});
    if (refresh && end) {
        dpp::component row;
        row.set_type(dpp::cot_action_row);
        row.add_component(button(dpp::cos_secondary, "Refresh", *refresh));
        row.add_component(button(dpp::cos_danger, "End conversation", *end));
        message.add_component(row);
    }
    return message;
}

auto conversation_file(const llm::conversation_info& open, std::string_view speaker) -> std::string {
    if (!open.latest) return {};
    const llm::conversation_snapshot& sent = *open.latest;
    std::string text = std::format("{}'s conversation in channel {}, as the model was given it for message {} ({}, {}).\n", speaker,
                                   open.channel, sent.message_id, llm::to_string(sent.how), sent.model);
    text += "Everyone in it is an alias; the model never sees a Discord name or id.\n";
    const auto section = [&text](std::string_view title, std::string_view content) {
        text += std::format("\n===== {} =====\n\n{}\n", title, util::is_blank(content) ? std::string_view("(empty)") : content);
    };
    section("Instructions (the same every time, and cached)", sent.instructions);
    section("Memories and the time (new each time)", sent.context);
    section("The conversation and the message to answer", sent.transcript);
    if (!sent.tools_run.empty()) {
        std::string tools;
        for (const std::string& name : sent.tools_run) {
            tools += tools.empty() ? name : ", " + name;
        }
        section("Tools it ran", tools);
    }
    section("What it wrote, before names were put back", sent.answer);
    return text;
}

// --------------------------------------------------------------------------
// The command
// --------------------------------------------------------------------------

auto llm_command::chosen_sessions(const dpp::slashcommand_t& event) const -> std::vector<llm::conversation_info> {
    std::vector<llm::conversation_info> found;
    if (services_.windows == nullptr) return found;
    const dpp::snowflake guild = event.command.guild_id;
    const llm::llm_settings settings = llm::load_llm_settings(*services_.settings, guild, *services_.section);

    const std::string named(util::trim(string_option(event, "session")));
    if (!named.empty()) {
        const auto key = parse_session_key(named);
        if (!key) return found;
        // Only this server's: a key typed by hand could name another's.
        if (auto one = services_.windows->find(key->first, key->second, settings.conversation); one && one->guild == guild) {
            found.push_back(std::move(*one));
        }
        return found;
    }
    for (llm::conversation_info& each : services_.windows->open_in(guild, settings.conversation)) {
        if (each.channel == event.command.channel_id) found.push_back(std::move(each));
    }
    return found;
}

auto llm_command::conversations(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void> {
    const dpp::snowflake guild = event.command.guild_id;
    const llm::llm_settings settings = llm::load_llm_settings(*services_.settings, guild, *services_.section);
    const std::map<std::int64_t, std::string> speakers = persona_names(services_.personas, guild);

    if (action == "list") {
        const std::vector<llm::conversation_info> open =
            services_.windows == nullptr ? std::vector<llm::conversation_info>{} : services_.windows->open_in(guild, settings.conversation);
        co_await event.co_reply(result(event, render_conversations(open, speakers, settings.conversation)));
        co_return;
    }
    if (action != "view" && action != "end") {
        co_await event.co_reply(refusal(event, "i don't know that subcommand"));
        co_return;
    }

    std::vector<llm::conversation_info> chosen = chosen_sessions(event);
    if (chosen.empty()) {
        const bool named = !util::is_blank(string_option(event, "session"));
        co_await event.co_reply(refusal(event, !settings.conversation.enabled ? "conversation mode is off here, so none is open"
                                               : named
                                                   ? "that conversation isn't open any more; `/llm conversation list` shows those that are"
                                                   : "no conversation is open in this channel; pick one in `session`"));
        co_return;
    }

    if (action == "view") {
        // Without a session, the one in this channel that replied last.
        const auto latest = std::ranges::max_element(chosen, {}, &llm::conversation_info::last_reply);
        co_await event.co_reply(result(event, render_conversation(*latest, speaker_of(latest->persona, speakers), settings.conversation)));
        co_return;
    }

    std::string ended;
    for (const llm::conversation_info& each : chosen) {
        if (!services_.windows->close(each.channel, each.persona)) continue;
        const std::string who = speaker_of(each.persona, speakers);
        util::log().info("{}'s conversation in channel {} ended by {}", who, each.channel, describe_user(event.command.get_issuing_user()));
        if (!ended.empty()) ended += ", ";
        ended += std::format("{}'s in <#{}>", who, each.channel);
    }
    co_await event.co_reply(result(event, ended.empty()
                                              ? std::string("it had ended already")
                                              : std::format("ended {}; it answers there again once someone addresses it", ended)));
}

auto llm_command::complete_session(const dpp::autocomplete_t& event, std::string_view typed) const -> void {
    dpp::interaction_response reply(dpp::ir_autocomplete_reply);
    // Which channels have a conversation is for those who may see them.
    if (services_.windows != nullptr && manages_server(event)) {
        const dpp::snowflake guild = event.command.guild_id;
        const llm::llm_settings settings = llm::load_llm_settings(*services_.settings, guild, *services_.section);
        const std::map<std::int64_t, std::string> speakers = persona_names(services_.personas, guild);
        const std::string wanted = util::to_lower(util::trim(typed));
        std::size_t offered = 0;
        for (const llm::conversation_info& each : services_.windows->open_in(guild, settings.conversation)) {
            if (offered == 25) break;
            const std::string label =
                util::truncate(std::format("{} · {} · joined in {} of {}", channel_name(each.channel), speaker_of(each.persona, speakers),
                                           each.unprompted, settings.conversation.replies),
                               choice_limit);
            if (!wanted.empty() && !util::to_lower(label).contains(wanted)) continue;
            reply.add_autocomplete_choice(dpp::command_option_choice(label, session_key(each.channel, each.persona)));
            ++offered;
        }
    }
    event.owner->interaction_response_create(event.command.id, event.command.token, reply);
}

// --------------------------------------------------------------------------
// The buttons
// --------------------------------------------------------------------------

auto llm_panels::conversation_button(const dpp::interaction_create_t& event, const ui::page_state& state) const -> void {
    // Discord only shows the message to whoever ran the command, but a
    // button can outlive a role change.
    if (!manages_server(event)) {
        ui::answer_privately(event, "conversations need Manage Server");
        return;
    }
    const dpp::snowflake guild = event.command.guild_id;
    const llm::llm_settings settings = llm::load_llm_settings(*services_.settings, guild, *services_.section);
    const auto key = parse_session_key(state.argument);
    const std::map<std::int64_t, std::string> speakers = persona_names(services_.personas, guild);
    const auto open =
        key && services_.windows != nullptr ? services_.windows->find(key->first, key->second, settings.conversation) : std::nullopt;
    if (!open || open->guild != guild) {
        dpp::message gone("That conversation isn't open any more.");
        ui::update_panel(event, std::move(gone));
        return;
    }

    const std::string who = speaker_of(open->persona, speakers);
    if (state.view == llm_conversation_end_view) {
        services_.windows->close(open->channel, open->persona);
        util::log().info("{}'s conversation in channel {} ended by {}", who, open->channel,
                         describe_user(event.command.get_issuing_user()));
        ui::update_panel(
            event, dpp::message(std::format("Ended {}'s conversation in <#{}>. It answers there again once someone addresses it.", who,
                                            open->channel)));
        return;
    }
    ui::update_panel(event, render_conversation(*open, who, settings.conversation));
}

} // namespace latibot::commands
