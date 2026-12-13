#include "commands.hpp"

#include "render.hpp"

#include "core/commands/options.hpp"
#include "core/config/bootstrap.hpp"
#include "core/config/guild_settings.hpp"
#include "core/ports/clock.hpp"
#include "core/ports/discord_gateway.hpp"
#include "core/ui/interaction.hpp"
#include "core/util/log.hpp"
#include "core/util/text.hpp"

#include <dpp/cluster.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <utility>

namespace latibot::imagegen {
namespace {

using namespace std::chrono_literals;

/// How long an /imagine reply is edited: its token lasts 15 minutes.
constexpr auto reply_editable_for = 14min;

/// Discord's ceilings: an option's text, a choice's name, how many choices.
constexpr std::int64_t prompt_limit = 1500;
constexpr std::size_t choice_name_limit = 100;
constexpr std::size_t choice_limit = 25;
/// The most a cap may be set to.
constexpr std::int64_t cap_limit = 1000;

/// How somebody is shown here: their nickname, display name or username.
auto display_name(const dpp::interaction_create_t& event) -> std::string {
    std::string name = event.command.member.get_nickname();
    const dpp::user& who = event.command.get_issuing_user();
    if (name.empty()) name = who.global_name;
    if (name.empty()) name = who.username;
    return name;
}

auto plain(std::string text) -> dpp::message {
    dpp::message message(std::move(text));
    message.set_allowed_mentions();
    return message;
}

/// Answers a button with a private note once `work` has said what it is:
/// "thinking…" first, since the laptop may take longer than Discord waits.
auto answer_later(dpp::interaction_create_t event, dpp::task<std::string> work) -> dpp::task<void> {
    const auto thinking = co_await event.co_thinking(true);
    const std::string text = co_await std::move(work);
    if (thinking.is_error()) co_return;
    const auto edited = co_await event.co_edit_original_response(plain(text));
    if (edited.is_error()) util::log().debug("couldn't answer an imagegen button: {}", edited.get_error().message);
}

auto parse_row(std::string_view text) -> std::optional<std::int64_t> {
    std::int64_t row = 0;
    const auto [stop, error] = std::from_chars(text.data(), text.data() + text.size(), row);
    if (error != std::errc{} || stop != text.data() + text.size() || row <= 0) return std::nullopt;
    return row;
}

auto is_trusted_user(const config::bootstrap& settings, dpp::snowflake user) -> bool {
    return std::ranges::find(settings.trusted_users, user) != settings.trusted_users.end();
}

auto shapes_text(const std::vector<std::string>& shapes) -> std::string {
    std::string out;
    for (const std::string& each : shapes) {
        if (!out.empty()) out += ", ";
        out += each;
    }
    return out;
}

auto cap_option(std::string name, std::string description) -> dpp::command_option {
    return dpp::command_option(dpp::co_integer, std::move(name), std::move(description), false).set_min_value(0).set_max_value(cap_limit);
}

auto user_option(std::string description, bool required) -> dpp::command_option {
    return dpp::command_option(dpp::co_user, "user", std::move(description), required);
}

auto checked_int(std::optional<std::int64_t> value) -> std::optional<int> {
    if (!value) return std::nullopt;
    return static_cast<int>(std::clamp<std::int64_t>(*value, 0, cap_limit));
}

} // namespace

auto age_restricted(const dpp::interaction& interaction, const ports::discord_gateway& gateway) -> bool {
    if (interaction.channel.is_nsfw()) return true;
    // A thread is as age-restricted as the channel it is in.
    std::optional<dpp::snowflake> parent = gateway.thread_parent(interaction.channel_id);
    const dpp::channel_type type = interaction.channel.get_type();
    const bool thread =
        type == dpp::CHANNEL_PUBLIC_THREAD || type == dpp::CHANNEL_PRIVATE_THREAD || type == dpp::CHANNEL_ANNOUNCEMENT_THREAD;
    if (!parent && thread && !interaction.channel.parent_id.empty()) parent = interaction.channel.parent_id;
    if (!parent) {
        const auto details = gateway.channel_details(interaction.channel_id);
        return details && details->age_restricted;
    }
    const auto details = gateway.channel_details(*parent);
    return details && details->age_restricted;
}

auto server_nsfw_policy(const config::guild_settings& settings, dpp::snowflake guild) -> nsfw_policy {
    return parse_nsfw_policy(settings.get(guild, nsfw_setting, "off")).value_or(nsfw_policy::off);
}

auto parse_seed(std::string_view typed) -> std::optional<std::string> {
    const std::string_view digits = util::trim(typed);
    if (digits.empty() || digits.size() > 20) return std::nullopt;
    std::uint64_t seed = 0;
    const auto [stop, error] = std::from_chars(digits.data(), digits.data() + digits.size(), seed);
    if (error != std::errc{} || stop != digits.data() + digits.size()) return std::nullopt;
    return std::to_string(seed);
}

// --------------------------------------------------------------------------
// /imagine
// --------------------------------------------------------------------------

imagine_command::imagine_command(imagegen_parts parts)
    : info_{.name = "imagine",
            .description = "Make an image from a prompt.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = std::nullopt,
            .guild_only = true,
            .responses = {.result = 0, .refusal = dpp::m_ephemeral, .post = 0},
            .subcommand_responses = {}},
      parts_(std::move(parts)) {}

auto imagine_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);
    payload.add_option(dpp::command_option(dpp::co_string, "prompt", "What to make.", true).set_min_length(1).set_max_length(prompt_limit));
    payload.add_option(dpp::command_option(dpp::co_string, "model", "Which model makes it. The first in the list if you don't pick.", false)
                           .set_auto_complete(true));
    dpp::command_option shape(dpp::co_string, "shape", "Its shape. Square if you don't pick.", false);
    for (const std::string_view each : every_shape)
        shape.add_choice(dpp::command_option_choice(std::string(each), std::string(each)));
    payload.add_option(shape);
    payload.add_option(
        dpp::command_option(dpp::co_string, "seed", "A number, to make the same image again. Random if you don't pick.", false)
            .set_max_length(20));
    payload.add_option(
        dpp::command_option(dpp::co_boolean, "nsfw", "NSFW mode: only in age-restricted channels, where this server allows it.", false));
    return payload;
}

auto imagine_command::autocomplete(const dpp::autocomplete_t& event) const -> void {
    const dpp::command_option* focused = commands::focused_option(event.options);
    if (focused == nullptr || focused->name != "model" || event.owner == nullptr) return;

    parts_.service->refresh_models_soon(
        [detach = parts_.detach](dpp::task<void> work) { detach(std::move(work), "listing the image models"); });

    const auto* typed = std::get_if<std::string>(&focused->value);
    const std::string wanted = util::to_lower(typed == nullptr ? std::string_view{} : util::trim(*typed));
    dpp::interaction_response reply(dpp::ir_autocomplete_reply);
    std::size_t offered = 0;
    for (const model_info& model : parts_.service->models()) {
        if (offered == choice_limit) break;
        if (!wanted.empty() && !util::to_lower(model.label).contains(wanted) && !util::to_lower(model.id).contains(wanted)) continue;
        std::string shown = model.description.empty() ? model.label : std::format("{} — {}", model.label, model.description);
        reply.add_autocomplete_choice(dpp::command_option_choice(util::truncate(shown, choice_name_limit), model.id));
        ++offered;
    }
    event.owner->interaction_response_create(event.command.id, event.command.token, reply);
}

auto imagine_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const dpp::snowflake guild = event.command.guild_id;
    const dpp::user& who = event.command.get_issuing_user();
    image_service& service = *parts_.service;

    if (!service.api().configured()) {
        co_await event.co_reply(refusal(event, "image gen isn't set up on this bot"));
        co_return;
    }
    if (!parts_.settings->get_bool(guild, enabled_setting, false)) {
        co_await event.co_reply(refusal(event, "image gen is off in this server; an admin can turn it on with `/imagegen enable`"));
        co_return;
    }
    if (parts_.blocks->blocks(guild, who.id)) {
        co_await event.co_reply(refusal(event, "you can't use /imagine here"));
        co_return;
    }

    const std::string prompt(util::trim(commands::string_option(event, "prompt")));
    if (prompt.empty()) {
        co_await event.co_reply(refusal(event, "what should i make? `/imagine` needs a prompt"));
        co_return;
    }

    std::string seed;
    if (const std::string typed = commands::string_option(event, "seed"); !util::is_blank(typed)) {
        const auto read = parse_seed(typed);
        if (!read) {
            co_await event.co_reply(refusal(event, "a seed is a whole number, up to 20 digits"));
            co_return;
        }
        seed = *read;
    }

    std::string shape = commands::string_option(event, "shape");
    if (shape.empty()) shape = "square";

    // NSFW: an age-restricted channel, and the server and its admins'
    // say-so for this person (§2.4). Whether NSFW mode is on, and which
    // models it allows, the laptop decides: its 403 says which.
    const bool nsfw = commands::bool_option(event, "nsfw").value_or(false);
    if (nsfw) {
        if (!age_restricted(event.command, *parts_.gateway)) {
            co_await event.co_reply(refusal(event, "NSFW images are only for age-restricted channels"));
            co_return;
        }
        if (!nsfw_allowed(server_nsfw_policy(*parts_.settings, guild), parts_.nsfw->get(guild, who.id))) {
            co_await event.co_reply(refusal(event, "NSFW images aren't allowed for you here"));
            co_return;
        }
    }

    // The model, from the list the laptop last gave. Without one yet, the
    // laptop decides: it knows its own.
    std::string model(util::trim(commands::string_option(event, "model")));
    const std::vector<model_info> models = service.models();
    const model_info* chosen = nullptr;
    if (!models.empty()) {
        chosen = model.empty() ? &models.front() : find_model(models, model);
        if (chosen == nullptr) {
            co_await event.co_reply(refusal(
                event, std::format("i don't know a model called {}; pick one from the list", util::plain_text(util::truncate(model, 80)))));
            co_return;
        }
        if (std::ranges::find(chosen->shapes, shape) == chosen->shapes.end()) {
            co_await event.co_reply(refusal(event, std::format("{} only makes {}", chosen->label, shapes_text(chosen->shapes))));
            co_return;
        }
        model = chosen->id;
    }

    image_job job;
    job.guild_id = guild;
    job.channel_id = event.command.channel_id;
    job.user_id = who.id;
    job.model = model;
    job.shape = shape;
    job.prompt = prompt;
    job.seed = seed;
    job.mode = nsfw ? "nsfw" : "sfw";
    const auto now = std::chrono::floor<std::chrono::seconds>(parts_.clock->now());
    const auto reservation = parts_.jobs->reserve(job, parts_.caps->effective(guild, who.id), now);
    if (const auto* over = std::get_if<over_cap>(&reservation)) {
        co_await event.co_reply(refusal(event, describe_over_cap(*over)));
        co_return;
    }
    const std::int64_t row = std::get<reserved>(reservation).id;

    co_await defer(event);
    if (const auto original = co_await event.co_get_original_response(); !original.is_error()) {
        parts_.jobs->set_reply(row, std::get<dpp::message>(original.value).id);
    }

    if (model.empty()) {
        // No list yet: the laptop's first.
        const auto listed = co_await service.refresh_models();
        if (!listed || listed->empty()) {
            parts_.jobs->forget(row);
            co_await answer_deferred(event, result(event, plain(listed ? std::string("the laptop has no models for me yet")
                                                                       : describe_failure(listed.error()))));
            co_return;
        }
        const model_info& first = listed->front();
        if (std::ranges::find(first.shapes, shape) == first.shapes.end()) {
            parts_.jobs->forget(row);
            co_await answer_deferred(event, result(event, plain(std::format("{} only makes {}", first.label, shapes_text(first.shapes)))));
            co_return;
        }
        parts_.jobs->set_model(row, first.id);
    }

    submit_outcome outcome = co_await service.submit(row, display_name(event));
    if (!outcome.taken) {
        dpp::message reply = std::move(outcome.reply);
        if (outcome.offline && service.has_gpu_switch() && !service.admins.empty()) {
            if (service.is_admin(who.id)) {
                reply.content += "\n-# `/imagegen gpu on` turns it on";
            } else {
                dpp::component row_of_buttons;
                row_of_buttons.add_component(button(ask_view, "", "Ask an admin to turn it on", dpp::cos_secondary));
                reply.add_component(row_of_buttons);
            }
        }
        co_await answer_deferred(event, result(event, std::move(reply)));
        co_return;
    }

    co_await answer_deferred(event, result(event, std::move(outcome.reply)));
    const live_reply live{.application_id = event.command.application_id,
                          .token = event.command.token,
                          .until = parts_.clock->steady_now() + reply_editable_for};
    parts_.detach(service.follow(row, live), std::format("following image {}", row));
}

// --------------------------------------------------------------------------
// /gallery
// --------------------------------------------------------------------------

gallery_command::gallery_command(imagegen_parts parts)
    : info_{.name = "gallery",
            .description = "The images made here with /imagine.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = std::nullopt,
            .guild_only = true,
            .responses = {.result = dpp::m_ephemeral, .refusal = dpp::m_ephemeral, .post = 0},
            .subcommand_responses = {}},
      parts_(std::move(parts)) {}

auto gallery_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);
    payload.add_option(user_option("Only theirs.", false));
    return payload;
}

auto gallery_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const dpp::snowflake guild = event.command.guild_id;
    const std::optional<dpp::snowflake> person = commands::snowflake_option(event, "user");
    // NSFW images are listed only where they may be shown.
    const bool with_nsfw = age_restricted(event.command, *parts_.gateway);
    co_await event.co_reply(
        result(event, render_gallery(parts_.jobs->gallery(guild, person, with_nsfw), parts_.service->models(), person, 0)));
}

// --------------------------------------------------------------------------
// /imagegen
// --------------------------------------------------------------------------

imagegen_command::imagegen_command(imagegen_parts parts)
    : info_{.name = "imagegen",
            .description = "Set up /imagine here: turn it on, block people, set limits.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = dpp::permission(dpp::p_manage_guild),
            .guild_only = true,
            .responses = {.result = dpp::m_ephemeral, .refusal = dpp::m_ephemeral, .post = 0},
            .subcommand_responses = {}},
      parts_(std::move(parts)) {}

auto imagegen_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);

    payload.add_option(dpp::command_option(dpp::co_sub_command, "enable", "Let people here use /imagine."));
    payload.add_option(dpp::command_option(dpp::co_sub_command, "disable", "Stop people here using /imagine."));
    payload.add_option(dpp::command_option(dpp::co_sub_command, "status", "Whether it's on, the laptop, its models and the GPU."));

    dpp::command_option blacklist(dpp::co_sub_command_group, "blacklist", "Who may not use /imagine here.");
    dpp::command_option block_add(dpp::co_sub_command, "add", "Stop someone using /imagine here.");
    block_add.add_option(user_option("Who.", true));
    dpp::command_option block_remove(dpp::co_sub_command, "remove", "Let someone use /imagine here again.");
    block_remove.add_option(user_option("Who.", true));
    blacklist.add_option(block_add);
    blacklist.add_option(block_remove);
    blacklist.add_option(dpp::command_option(dpp::co_sub_command, "list", "Who may not."));
    payload.add_option(blacklist);

    dpp::command_option caps_group(dpp::co_sub_command_group, "caps", "How many images people may make. 0 is no limit.");
    dpp::command_option caps_set(dpp::co_sub_command, "set", "Set the limits, for everyone here or for one person.");
    caps_set.add_option(user_option("Only for them. Everyone here if you don't pick.", false));
    caps_set.add_option(cap_option("per_minute", "Images a minute; 0 for no limit."));
    caps_set.add_option(cap_option("per_hour", "Images an hour; 0 for no limit."));
    caps_set.add_option(cap_option("per_day", "Images a day; 0 for no limit."));
    caps_set.add_option(cap_option("at_once", "Images being made at once; 0 for no limit."));
    dpp::command_option caps_show(dpp::co_sub_command, "show", "Show the limits, for everyone here or for one person.");
    caps_show.add_option(user_option("Only theirs.", false));
    dpp::command_option caps_clear(dpp::co_sub_command, "clear", "Go back to the defaults, for everyone here or one person.");
    caps_clear.add_option(user_option("Only theirs.", false));
    caps_group.add_option(caps_set);
    caps_group.add_option(caps_show);
    caps_group.add_option(caps_clear);
    payload.add_option(caps_group);

    dpp::command_option gpu_group(dpp::co_sub_command_group, "gpu", "Give the laptop's GPU to image gen. The bot's trusted users only.");
    dpp::command_option gpu_on(dpp::co_sub_command, "on", "Turn image gen on for some hours.");
    gpu_on.add_option(
        dpp::command_option(dpp::co_integer, "hours", "How long; it goes back by itself after.", false).set_min_value(1).set_max_value(8));
    gpu_group.add_option(gpu_on);
    gpu_group.add_option(dpp::command_option(dpp::co_sub_command, "off", "Give the GPU back now, if nothing is being made."));
    gpu_group.add_option(dpp::command_option(dpp::co_sub_command, "status", "Who has the GPU, and until when."));
    payload.add_option(gpu_group);

    dpp::command_option nsfw_group(dpp::co_sub_command_group, "nsfw", "Who may ask /imagine for NSFW images here.");
    dpp::command_option nsfw_server(dpp::co_sub_command, "server", "Nobody, everybody, or only the people allowed one by one.");
    dpp::command_option policy(dpp::co_string, "who", "Who may.", true);
    for (const nsfw_policy each : {nsfw_policy::off, nsfw_policy::everyone, nsfw_policy::listed}) {
        policy.add_choice(dpp::command_option_choice(std::string(to_string(each)), std::string(to_string(each))));
    }
    nsfw_server.add_option(policy);
    dpp::command_option nsfw_user(dpp::co_sub_command, "user", "Allow or deny one person; a denial always wins.");
    nsfw_user.add_option(user_option("Who.", true));
    dpp::command_option choice(dpp::co_string, "action", "Allow, deny, or back to the server's setting.", true);
    for (const std::string_view each : {"allow", "deny", "reset"})
        choice.add_choice(dpp::command_option_choice(std::string(each), std::string(each)));
    nsfw_user.add_option(choice);
    nsfw_group.add_option(nsfw_server);
    nsfw_group.add_option(nsfw_user);
    nsfw_group.add_option(dpp::command_option(dpp::co_sub_command, "show", "The setting here, and who is allowed or denied."));
    payload.add_option(nsfw_group);

    return payload;
}

auto imagegen_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const std::string action = commands::subcommand_path(event.command.get_command_interaction());
    const dpp::snowflake guild = event.command.guild_id;

    if (action == "enable" || action == "disable") {
        const bool on = action == "enable";
        parts_.settings->set_bool(guild, enabled_setting, on);
        util::log().info("/imagine turned {} in guild {} by {}", on ? "on" : "off", guild,
                         commands::describe_user(event.command.get_issuing_user()));
        std::string said = on ? "people here can use `/imagine` now" : "`/imagine` is off here now";
        if (on && !parts_.service->api().configured()) said += ", but this bot has no laptop set up, so it won't work yet";
        co_await event.co_reply(result(event, said));
    } else if (action == "status") {
        co_await status(event);
    } else if (action.starts_with("blacklist ")) {
        co_await blacklist(event, std::string_view(action).substr(10));
    } else if (action.starts_with("caps ")) {
        co_await set_caps(event, std::string_view(action).substr(5));
    } else if (action.starts_with("nsfw ")) {
        co_await nsfw(event, std::string_view(action).substr(5));
    } else if (action.starts_with("gpu ")) {
        co_await gpu(event, std::string_view(action).substr(4));
    } else {
        co_await event.co_reply(refusal(event, "i don't know that subcommand"));
    }
}

auto imagegen_command::status(const dpp::slashcommand_t& event) -> dpp::task<void> {
    image_service& service = *parts_.service;
    const dpp::snowflake guild = event.command.guild_id;
    co_await defer(event);

    std::string said = parts_.settings->get_bool(guild, enabled_setting, false)
                           ? "`/imagine` is on here.\n"
                           : "`/imagine` is off here; `/imagegen enable` turns it on.\n";
    if (!service.api().configured()) {
        said += "This bot has no laptop set up: `imagegen.url` in config.json, and COMFY_BOT_TOKEN.";
        co_await answer_deferred(event, result(event, plain(said)));
        co_return;
    }

    const auto health = co_await service.api().health();
    if (!health) {
        said += std::format("The laptop: {}.", describe_failure(health.error()));
    } else {
        said += std::format("The laptop is {}, with {} image{} queued.", health->ok ? "up" : "up but unwell", health->queue_length,
                            health->queue_length == 1 ? "" : "s");
        if (health->version != api_version) {
            said += std::format(" It speaks version {} of the API, and i speak {}, so expect trouble.", health->version, api_version);
        }
        if (const auto models = co_await service.refresh_models(); models && !models->empty()) {
            said += "\nModels: ";
            for (std::size_t at = 0; at < models->size(); ++at) {
                if (at > 0) said += ", ";
                said += (*models)[at].label;
            }
            said += ".";
        }
    }

    if (service.has_gpu_switch()) {
        const gpu_outcome gpu_state = co_await service.gpu("status");
        said += "\nThe GPU: ";
        said += gpu_state.status ? describe_gpu(*gpu_state.status) : describe_gpu_problem(gpu_state);
        said += ".";
    }
    co_await answer_deferred(event, result(event, plain(said)));
}

auto imagegen_command::blacklist(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void> {
    const dpp::snowflake guild = event.command.guild_id;
    if (action == "list") {
        const std::vector<dpp::snowflake> blocked = parts_.blocks->list(guild);
        if (blocked.empty()) {
            co_await event.co_reply(result(event, "nobody here is blocked from `/imagine`"));
            co_return;
        }
        std::string said = "Blocked from `/imagine` here:";
        for (const dpp::snowflake each : blocked)
            said += std::format("\n- <@{}>", each.str());
        co_await event.co_reply(result(event, plain(util::truncate(said, 2000))));
        co_return;
    }

    const std::optional<dpp::snowflake> user = commands::snowflake_option(event, "user");
    if (!user) {
        co_await event.co_reply(refusal(event, "who?"));
        co_return;
    }
    const auto now = std::chrono::floor<std::chrono::seconds>(parts_.clock->now());
    if (action == "add") {
        const bool added = parts_.blocks->add(guild, *user, event.command.get_issuing_user().id, now);
        util::log().info("{} blocked from /imagine in guild {} by {}", *user, guild,
                         commands::describe_user(event.command.get_issuing_user()));
        co_await event.co_reply(result(event, plain(added ? std::format("<@{}> can't use `/imagine` here now", user->str())
                                                          : std::format("<@{}> was already blocked", user->str()))));
    } else {
        const bool removed = parts_.blocks->remove(guild, *user);
        co_await event.co_reply(result(event, plain(removed ? std::format("<@{}> can use `/imagine` here again", user->str())
                                                            : std::format("<@{}> wasn't blocked", user->str()))));
    }
}

auto imagegen_command::set_caps(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void> {
    const dpp::snowflake guild = event.command.guild_id;
    const std::optional<dpp::snowflake> person = commands::snowflake_option(event, "user");
    const dpp::snowflake whose = person.value_or(dpp::snowflake{});
    const std::string who = person ? std::format("<@{}>", person->str()) : std::string("everyone here");

    if (action == "set") {
        const cap_settings changed{.per_minute = checked_int(commands::int_option(event, "per_minute")),
                                   .per_hour = checked_int(commands::int_option(event, "per_hour")),
                                   .per_day = checked_int(commands::int_option(event, "per_day")),
                                   .at_once = checked_int(commands::int_option(event, "at_once"))};
        if (changed == cap_settings{}) {
            co_await event.co_reply(refusal(event, "set which? per_minute, per_hour, per_day or at_once"));
            co_return;
        }
        parts_.caps->set(guild, whose, changed);
        util::log().info("/imagine caps for {} in guild {} changed by {}", whose, guild,
                         commands::describe_user(event.command.get_issuing_user()));
    } else if (action == "clear") {
        if (!parts_.caps->clear(guild, whose)) {
            co_await event.co_reply(result(event, plain(std::format("{} had no limits of {} own", who, person ? "their" : "its"))));
            co_return;
        }
    }

    std::string said = std::format("Limits for {}: {}.", who, describe_caps(parts_.caps->effective(guild, whose)));
    if (!person) {
        const std::vector<dpp::snowflake> people = parts_.caps->people(guild);
        if (!people.empty()) {
            said += "\nPeople with their own:";
            for (const dpp::snowflake each : people) {
                said += std::format("\n- <@{}>: {}", each.str(), describe_caps(parts_.caps->effective(guild, each)));
            }
        }
    }
    co_await event.co_reply(result(event, plain(util::truncate(said, 2000))));
}

auto imagegen_command::gpu(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void> {
    image_service& service = *parts_.service;
    const dpp::user& who = event.command.get_issuing_user();
    if (!is_trusted_user(*parts_.bootstrap, who.id)) {
        co_await event.co_reply(refusal(event, "only the bot's trusted users can switch the laptop's GPU"));
        co_return;
    }
    if (!service.has_gpu_switch()) {
        co_await event.co_reply(refusal(event, "i have no way to switch it: there's no `imagegen.gpu_command` in my config"));
        co_return;
    }

    std::string command = "status";
    if (action == "on") {
        command = gpu_action_on(static_cast<int>(commands::int_option(event, "hours").value_or(service.config().gpu_hours)));
    } else if (action == "off") {
        command = "off";
    }
    util::log().info("/imagegen gpu {} by {}", command, commands::describe_user(who));

    co_await defer(event);
    const gpu_outcome outcome = co_await service.gpu(command);
    if (!outcome.status) {
        co_await answer_deferred(event, result(event, plain(describe_gpu_problem(outcome))));
        co_return;
    }
    std::string said = describe_gpu(*outcome.status);
    if (action == "on" && outcome.status->mode == "image" && outcome.status->by == "owner") {
        said = "the owner has image mode on already, so nothing changed: " + said;
    }
    co_await answer_deferred(event, result(event, plain(util::truncate(said, 2000))));
}

auto imagegen_command::nsfw(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void> {
    const dpp::snowflake guild = event.command.guild_id;
    if (action == "server") {
        const auto policy = parse_nsfw_policy(commands::string_option(event, "who"));
        if (!policy) {
            co_await event.co_reply(refusal(event, "off, everyone or listed?"));
            co_return;
        }
        parts_.settings->set(guild, nsfw_setting, to_string(*policy));
        util::log().info("/imagine nsfw set to {} in guild {} by {}", to_string(*policy), guild,
                         commands::describe_user(event.command.get_issuing_user()));
    } else if (action == "user") {
        const std::optional<dpp::snowflake> user = commands::snowflake_option(event, "user");
        const std::string chosen = commands::string_option(event, "action");
        if (!user || (chosen != "allow" && chosen != "deny" && chosen != "reset")) {
            co_await event.co_reply(refusal(event, "who, and allow, deny or reset?"));
            co_return;
        }
        if (chosen == "reset") {
            static_cast<void>(parts_.nsfw->reset(guild, *user));
        } else {
            parts_.nsfw->set(guild, *user, chosen == "allow");
        }
        util::log().info("/imagine nsfw {} for {} in guild {} by {}", chosen, *user, guild,
                         commands::describe_user(event.command.get_issuing_user()));
    }

    const nsfw_policy policy = server_nsfw_policy(*parts_.settings, guild);
    std::string said;
    switch (policy) {
    case nsfw_policy::off:
        said = "NSFW images are off here.";
        break;
    case nsfw_policy::everyone:
        said = "Everybody here may ask for NSFW images, but those denied.";
        break;
    case nsfw_policy::listed:
        said = "Only the people allowed one by one may ask for NSFW images here.";
        break;
    }
    said += " Either way only in age-restricted channels, and only while the laptop allows NSFW mode.";
    const auto people = parts_.nsfw->list(guild);
    if (!people.empty()) {
        said += "\nOne by one:";
        for (const auto& [user, allowed] : people)
            said += std::format("\n- <@{}>: {}", user.str(), allowed ? "allowed" : "denied");
    }
    co_await event.co_reply(result(event, plain(util::truncate(said, 2000))));
}

// --------------------------------------------------------------------------
// The buttons
// --------------------------------------------------------------------------

auto imagegen_panel::on_component(const dpp::interaction_create_t& event, const ui::page_state& state, const std::string& /*chosen*/)
    -> bool {
    image_service& service = *parts_.service;
    const dpp::snowflake user = event.command.get_issuing_user().id;

    if (state.view == gallery_view) {
        const std::optional<dpp::snowflake> person = state.argument.empty() ? std::nullopt : util::parse_snowflake(state.argument);
        const bool with_nsfw = age_restricted(event.command, *parts_.gateway);
        ui::update_panel(
            event, render_gallery(parts_.jobs->gallery(event.command.guild_id, person, with_nsfw), service.models(), person, state.page));
        return true;
    }

    if (state.view == ask_view) {
        if (!service.may_ask(event.command.guild_id, user)) {
            ui::answer_privately(event, "the admins were asked a moment ago; give them a bit");
            return true;
        }
        parts_.detach(ask_admins(event.command.guild_id, event.command.channel_id, user), "asking the admins to turn image gen on");
        ui::answer_privately(event, "asked the admins to turn it on");
        return true;
    }

    if (state.view == enable_view) {
        if (!service.is_admin(user)) {
            ui::answer_privately(event, "only the bot's trusted users can do that");
            return true;
        }
        int hours = service.config().gpu_hours;
        if (const auto row = parse_row(state.argument)) hours = static_cast<int>(std::clamp<std::int64_t>(*row, 1, 8));
        util::log().info("image gen turned on for {} h by {}, as asked", hours, user);
        parts_.detach(answer_later(event,
                                   [](image_service* switching, std::string command) -> dpp::task<std::string> {
                                       const gpu_outcome outcome = co_await switching->gpu(std::move(command));
                                       co_return outcome.status ? describe_gpu(*outcome.status) : describe_gpu_problem(outcome);
                                   }(&service, gpu_action_on(hours))),
                      "turning image gen on");
        return true;
    }

    const std::optional<std::int64_t> row = parse_row(state.argument);
    if (!row) return false;

    if (state.view == cancel_view) {
        const bool may_manage = commands::invoker_permissions(event).has(dpp::p_manage_guild);
        parts_.detach(answer_later(event, service.cancel(*row, user, may_manage)), "cancelling an image");
        return true;
    }
    if (state.view == release_view) {
        parts_.detach(answer_later(event, service.release(*row, user)), "releasing a held image");
        return true;
    }
    if (state.view == discard_view) {
        parts_.detach(answer_later(event, service.discard(*row, user)), "discarding a held image");
        return true;
    }
    return false;
}

auto imagegen_panel::ask_admins(dpp::snowflake guild, dpp::snowflake channel, dpp::snowflake user) -> dpp::task<void> {
    image_service& service = *parts_.service;
    if (!service.direct_message) co_return;
    const auto server = parts_.gateway->server_details(guild);
    const std::string name = server ? server->name : std::string("a server");
    for (const dpp::snowflake admin : service.admins) {
        const auto sent = co_await service.direct_message(admin, ask_note(user, name, channel, service.config().gpu_hours));
        if (!sent) util::log().info("couldn't ask {} to turn image gen on: {}", admin, sent.error().message);
    }
}

} // namespace latibot::imagegen
