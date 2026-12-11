#include "minecraft_command.hpp"

#include "core/commands/options.hpp"
#include "core/config/bootstrap.hpp"
#include "core/util/text.hpp"
#include "server.hpp"

#include <dpp/cluster.h>
#include <dpp/dispatcher.h>
#include <dpp/permissions.h>

#include <algorithm>
#include <format>

namespace latibot::minecraft {
namespace {

constexpr std::size_t choice_limit = 25;

constexpr std::string_view untrusted_server = "Minecraft is only for the servers in `trusted_guilds` in my config.json";
constexpr std::string_view untrusted_admin =
    "only an administrator of a server in `trusted_guilds` in my config.json, or someone in `trusted_users`, can do that";

/// Who ran a command, as the game and the log are told.
auto display_name(const dpp::slashcommand_t& event) -> std::string {
    std::string name = event.command.member.get_nickname();
    const dpp::user& who = event.command.get_issuing_user();
    if (name.empty()) name = who.global_name;
    if (name.empty()) name = who.username;
    return name;
}

auto trusted_server(const config::bootstrap& trust, dpp::snowflake guild, dpp::snowflake user) -> bool {
    return std::ranges::find(trust.trusted_guilds, guild) != trust.trusted_guilds.end() ||
           std::ranges::find(trust.trusted_users, user) != trust.trusted_users.end();
}

auto reply_with(const commands::command& to, const dpp::slashcommand_t& event, const reply& said) -> dpp::message {
    return said.refused ? to.refusal(event, said.text) : to.result(event, said.text);
}

/// Answers an autocomplete with these names.
auto offer(const dpp::autocomplete_t& event, const std::vector<std::string>& names, std::string_view typed) -> void {
    if (event.owner == nullptr) return;
    dpp::interaction_response reply(dpp::ir_autocomplete_reply);
    for (const std::string& each : name_choices(names, typed)) {
        reply.add_autocomplete_choice(dpp::command_option_choice(each, each));
    }
    event.owner->interaction_response_create(event.command.id, event.command.token, reply);
}

auto typed_text(const dpp::command_option& focused) -> std::string_view {
    const auto* typed = std::get_if<std::string>(&focused.value);
    return typed == nullptr ? std::string_view{} : std::string_view(*typed);
}

auto player_option(std::string_view description, bool required, bool completed) -> dpp::command_option {
    return dpp::command_option(dpp::co_string, "player", std::string(description), required)
        .set_max_length(16)
        .set_auto_complete(completed);
}

} // namespace

auto name_choices(const std::vector<std::string>& names, std::string_view typed) -> std::vector<std::string> {
    const std::string wanted = util::to_lower(util::trim(typed));
    std::vector<std::string> starts;
    std::vector<std::string> contains;
    for (const std::string& each : names) {
        const std::string lower = util::to_lower(each);
        if (lower.starts_with(wanted)) {
            starts.push_back(each);
        } else if (lower.contains(wanted)) {
            contains.push_back(each);
        }
    }
    starts.insert(starts.end(), contains.begin(), contains.end());
    if (starts.size() > choice_limit) starts.resize(choice_limit);
    return starts;
}

// --------------------------------------------------------------------------

mc_command::mc_command(minecraft_server& server, const config::bootstrap& trust)
    : info_{.name = "mc",
            .description = "The Minecraft server: who's on, your linked accounts, and who you're watching for.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = std::nullopt,
            .guild_only = true,
            .responses = {.result = dpp::m_ephemeral, .refusal = dpp::m_ephemeral, .post = 0},
            // Who's on is for everybody in the channel.
            .subcommand_responses = {{"status", {.result = 0, .refusal = std::nullopt, .post = std::nullopt}}}},
      server_(&server),
      trust_(&trust) {}

auto mc_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);

    dpp::command_option status(dpp::co_sub_command, "status", "Is the server up, and who's on?");

    dpp::command_option link(dpp::co_sub_command, "link", "Link your Minecraft account, which puts it on the allowlist.");
    link.add_option(dpp::command_option(dpp::co_string, "name", "Your Minecraft name.", true).set_max_length(16));

    dpp::command_option unlink(dpp::co_sub_command, "unlink", "Unlink one of your accounts, which takes it off the allowlist.");
    unlink.add_option(dpp::command_option(dpp::co_string, "name", "Which account.", true).set_max_length(16).set_auto_complete(true));

    dpp::command_option accounts(dpp::co_sub_command, "accounts", "The Minecraft accounts linked to you.");

    dpp::command_option watch(dpp::co_sub_command, "watch", "Get a DM when someone joins the server.");
    watch.add_option(player_option("Who. Leave it out for anyone.", false, true));

    dpp::command_option unwatch(dpp::co_sub_command, "unwatch", "Stop the DMs about someone.");
    unwatch.add_option(player_option("Who. Leave it out for anyone.", false, true));

    dpp::command_option watches(dpp::co_sub_command, "watches", "Who you get a DM about.");

    payload.add_option(status);
    payload.add_option(link);
    payload.add_option(unlink);
    payload.add_option(accounts);
    payload.add_option(watch);
    payload.add_option(unwatch);
    payload.add_option(watches);
    return payload;
}

auto mc_command::autocomplete(const dpp::autocomplete_t& event) const -> void {
    const dpp::command_option* focused = commands::focused_option(event.options);
    if (focused == nullptr) return;
    const dpp::snowflake user = event.command.get_issuing_user().id;
    if (focused->name == "name") {
        // Only their own: unlinking anybody else's is /mcadmin's.
        offer(event, server_->linked_names(user), typed_text(*focused));
    } else if (focused->name == "player") {
        std::vector<std::string> names = server_->online_names();
        for (const std::string& each : server_->linked_names(std::nullopt)) {
            if (std::ranges::find(names, each) == names.end()) names.push_back(each);
        }
        offer(event, names, typed_text(*focused));
    }
}

auto mc_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const dpp::snowflake user = event.command.get_issuing_user().id;
    if (!trusted_server(*trust_, event.command.guild_id, user)) {
        co_await event.co_reply(refusal(event, untrusted_server));
        co_return;
    }
    const std::string action = commands::subcommand_path(event.command.get_command_interaction());

    if (action == "accounts") {
        co_await event.co_reply(reply_with(*this, event, server_->accounts(user)));
    } else if (action == "watch") {
        co_await event.co_reply(reply_with(*this, event, server_->watch(user, commands::string_option(event, "player"))));
    } else if (action == "unwatch") {
        co_await event.co_reply(reply_with(*this, event, server_->unwatch(user, commands::string_option(event, "player"))));
    } else if (action == "watches") {
        co_await event.co_reply(reply_with(*this, event, server_->watches(user)));
    } else {
        // The rest wait on the server, Mojang or the control command, which
        // can take longer than Discord's three seconds.
        co_await defer(event);
        reply said;
        if (action == "status") {
            said = co_await server_->status();
        } else if (action == "link") {
            said = co_await server_->link(user, commands::string_option(event, "name"), user);
        } else if (action == "unlink") {
            said = co_await server_->unlink(commands::string_option(event, "name"), user);
        } else {
            said = refuse("i don't know that one");
        }
        co_await answer_deferred(event, reply_with(*this, event, said));
    }
}

// --------------------------------------------------------------------------

mcadmin_command::mcadmin_command(minecraft_server& server, const config::bootstrap& trust)
    : info_{.name = "mcadmin",
            .description = "Run the Minecraft server: start and stop it, its console, bans, settings and its feed.",
            .aliases = {},
            .required_bot_permissions = 0,
            .default_member_permissions = dpp::permission(dpp::p_administrator),
            .guild_only = true,
            .responses = {.result = dpp::m_ephemeral, .refusal = dpp::m_ephemeral, .post = 0},
            .subcommand_responses = {}},
      server_(&server),
      trust_(&trust) {}

auto mcadmin_command::build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand {
    dpp::slashcommand payload = command::build(name, application_id);

    dpp::command_option start(dpp::co_sub_command, "start", "Start the server.");
    dpp::command_option stop(dpp::co_sub_command, "stop", "Stop the server. It stays stopped until started.");
    dpp::command_option restart(dpp::co_sub_command, "restart", "Restart the server, warning whoever's on.");
    restart.add_option(dpp::command_option(dpp::co_string, "reason", "Why, which the players are told.", false).set_max_length(200));
    dpp::command_option save(dpp::co_sub_command, "save", "Save the world now.");

    dpp::command_option console(dpp::co_sub_command, "command", "Run a console command, as the server's console would.");
    console.add_option(dpp::command_option(dpp::co_string, "command", "The command, with or without its /.", true).set_max_length(1000));

    dpp::command_option kick(dpp::co_sub_command, "kick", "Kick a player off the server.");
    kick.add_option(player_option("Who.", true, true));
    kick.add_option(dpp::command_option(dpp::co_string, "reason", "What they're shown.", false).set_max_length(200));

    dpp::command_option ban(dpp::co_sub_command, "ban", "Ban a player, for good or for a while.");
    ban.add_option(player_option("Who.", true, true));
    ban.add_option(dpp::command_option(dpp::co_string, "reason", "Why.", false).set_max_length(200));
    ban.add_option(dpp::command_option(dpp::co_integer, "hours", "For how long. Leave it out for good.", false)
                       .set_min_value(1)
                       .set_max_value(24 * 365));

    dpp::command_option unban(dpp::co_sub_command, "unban", "Lift a player's ban.");
    unban.add_option(player_option("Who.", true, false));
    dpp::command_option bans(dpp::co_sub_command, "bans", "Who's banned.");

    dpp::command_option setting(dpp::co_sub_command, "setting", "Show the server's settings, or change one.");
    dpp::command_option which(dpp::co_string, "name", "Which to change. Leave it out to see them all.", false);
    for (const setting_info& each : server_settings()) {
        which.add_choice(dpp::command_option_choice(std::string(each.name), std::string(each.name)));
    }
    setting.add_option(which);
    setting.add_option(dpp::command_option(dpp::co_string, "value", "Its new value.", false).set_max_length(200));

    dpp::command_option gamerule(dpp::co_sub_command, "gamerule", "Show the game rules, or change one.");
    gamerule.add_option(dpp::command_option(dpp::co_string, "rule", "Which. Leave it out to see them all.", false).set_auto_complete(true));
    gamerule.add_option(dpp::command_option(dpp::co_string, "value", "Its new value: true, false or a number.", false).set_max_length(20));

    dpp::command_option feed(dpp::co_sub_command, "feed", "Where the server's feed goes: joins, chat, deaths, up and down.");
    feed.add_option(dpp::command_option(dpp::co_channel, "channel", "Where. Leave it out to turn the feed off here.", false)
                        .add_channel_type(dpp::CHANNEL_TEXT));
    feed.add_option(dpp::command_option(dpp::co_boolean, "bridge", "Whether what's said there goes into the game too.", false));

    dpp::command_option live(dpp::co_sub_command, "livestatus", "Post a status message here that keeps itself up to date.");

    dpp::command_option link(dpp::co_sub_command, "link", "Link a Minecraft account to someone, and allowlist it.");
    link.add_option(dpp::command_option(dpp::co_user, "user", "Whose it is.", true));
    link.add_option(dpp::command_option(dpp::co_string, "name", "The Minecraft name.", true).set_max_length(16));

    dpp::command_option unlink(dpp::co_sub_command, "unlink", "Unlink anybody's account, and take it off the allowlist.");
    unlink.add_option(dpp::command_option(dpp::co_string, "name", "Which account.", true).set_max_length(16).set_auto_complete(true));

    dpp::command_option accounts(dpp::co_sub_command, "accounts", "Every linked account, and whose it is.");

    for (const dpp::command_option& each :
         {start, stop, restart, save, console, kick, ban, unban, bans, setting, gamerule, feed, live, link, unlink, accounts}) {
        payload.add_option(each);
    }
    return payload;
}

auto mcadmin_command::autocomplete(const dpp::autocomplete_t& event) const -> void {
    const dpp::command_option* focused = commands::focused_option(event.options);
    if (focused == nullptr) return;
    if (focused->name == "player") {
        offer(event, server_->online_names(), typed_text(*focused));
    } else if (focused->name == "rule") {
        offer(event, server_->gamerule_keys(), typed_text(*focused));
    } else if (focused->name == "name") {
        offer(event, server_->linked_names(std::nullopt), typed_text(*focused));
    }
}

auto mcadmin_command::execute(const dpp::slashcommand_t& event) -> dpp::task<void> {
    const dpp::snowflake user = event.command.get_issuing_user().id;
    const bool administrator = commands::invoker_permissions(event).has(dpp::p_administrator);
    if (!trust_->is_trusted(event.command.guild_id, user, administrator)) {
        co_await event.co_reply(refusal(event, untrusted_admin));
        co_return;
    }
    const std::string action = commands::subcommand_path(event.command.get_command_interaction());
    const std::string by = display_name(event);

    if (action == "feed") {
        const auto channel = commands::snowflake_option(event, "channel");
        const bool bridge = commands::bool_option(event, "bridge").value_or(false);
        co_await event.co_reply(reply_with(*this, event, server_->set_feed(event.command.guild_id, channel, bridge)));
        co_return;
    }
    if (action == "accounts") {
        co_await event.co_reply(reply_with(*this, event, server_->accounts(std::nullopt)));
        co_return;
    }

    co_await defer(event);
    reply said;
    if (action == "start") {
        said = co_await server_->start(by);
    } else if (action == "stop") {
        said = co_await server_->stop(by);
    } else if (action == "restart") {
        said = co_await server_->restart(by, commands::string_option(event, "reason"));
    } else if (action == "save") {
        said = co_await server_->save();
    } else if (action == "command") {
        said = co_await server_->console(commands::string_option(event, "command"), by);
    } else if (action == "kick") {
        said = co_await server_->kick(commands::string_option(event, "player"), commands::string_option(event, "reason"));
    } else if (action == "ban") {
        said = co_await server_->ban(commands::string_option(event, "player"), commands::string_option(event, "reason"),
                                     commands::int_option(event, "hours"), by);
    } else if (action == "unban") {
        said = co_await server_->unban(commands::string_option(event, "player"));
    } else if (action == "bans") {
        said = co_await server_->bans();
    } else if (action == "setting") {
        const std::string name = commands::string_option(event, "name");
        const std::string value = commands::string_option(event, "value");
        if (name.empty() || value.empty()) {
            said = co_await server_->settings();
        } else {
            said = co_await server_->set_setting(name, value);
        }
    } else if (action == "gamerule") {
        const std::string rule = commands::string_option(event, "rule");
        const std::string value = commands::string_option(event, "value");
        if (rule.empty() || value.empty()) {
            said = co_await server_->gamerules(rule);
        } else {
            said = co_await server_->set_gamerule(rule, value);
        }
    } else if (action == "livestatus") {
        said = co_await server_->post_live_status(event.command.guild_id, event.command.channel_id);
    } else if (action == "link") {
        const auto whose = commands::snowflake_option(event, "user");
        said = whose ? co_await server_->link(*whose, commands::string_option(event, "name"), user) : refuse("whose account is it?");
    } else if (action == "unlink") {
        said = co_await server_->unlink(commands::string_option(event, "name"), std::nullopt);
    } else {
        said = refuse("i don't know that one");
    }
    co_await answer_deferred(event, reply_with(*this, event, said));
}

} // namespace latibot::minecraft
