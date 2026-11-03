#include "llm/module.hpp"

#include "aliases.hpp"
#include "anthropic.hpp"
#include "ask.hpp"
#include "bot_tools.hpp"
#include "config_check.hpp"
#include "conversation.hpp"
#include "core/capabilities/bot_status.hpp"
#include "core/capabilities/link_replacements.hpp"
#include "core/capabilities/model_replies.hpp"
#include "core/capabilities/nickname_changes.hpp"
#include "core/capabilities/speech.hpp"
#include "core/commands/registry.hpp"
#include "core/config/bootstrap.hpp"
#include "core/events/stage_order.hpp"
#include "core/modules/capability_registry.hpp"
#include "core/modules/host.hpp"
#include "core/ports/clock.hpp"
#include "core/ui/panel_routes.hpp"
#include "core/util/env.hpp"
#include "core/util/log.hpp"
#include "discord_tools.hpp"
#include "documents.hpp"
#include "guards.hpp"
#include "llm_command.hpp"
#include "llm_config.hpp"
#include "llm_module.hpp"
#include "memory.hpp"
#include "memory_tools.hpp"
#include "module_tools.hpp"
#include "openai.hpp"
#include "persona_webhooks.hpp"
#include "personas.hpp"
#include "provider.hpp"
#include "reminders.hpp"
#include "responder.hpp"
#include "settings.hpp"
#include "spend.hpp"
#include "stage.hpp"
#include "talk_tool.hpp"
#include "tool_switches.hpp"
#include "tools.hpp"

#include <dpp/dpp.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace latibot::llm {

auto keys_from_environment() -> provider_keys {
    provider_keys keys;
    if (const auto key = util::env_var("ANTHROPIC_API_KEY"); key && !key->empty()) keys.anthropic = *key;
    if (const auto key = util::env_var("OPENAI_API_KEY"); key && !key->empty()) keys.openai = *key;
    return keys;
}

namespace {

// Append only: once a version has shipped, its SQL is never edited, and a
// change becomes the next version.
constexpr std::array<db::migration, 8> llm_steps{{
    {.version = 1, .name = "the language model", .sql = R"sql(
        -- Every call to a model and what it cost. The spend caps are sums
        -- over this, so a restart does not reset them. The price is stored
        -- with each row rather than worked out when read, so a price change
        -- applies from then on.
        CREATE TABLE llm_usage (
            id                 INTEGER PRIMARY KEY,
            guild_id           INTEGER NOT NULL,
            model              TEXT    NOT NULL,
            input_tokens       INTEGER NOT NULL,
            output_tokens      INTEGER NOT NULL,
            cache_write_tokens INTEGER NOT NULL,
            cache_read_tokens  INTEGER NOT NULL,
            cost_usd           REAL    NOT NULL,
            at                 INTEGER NOT NULL      -- Unix seconds
        );

        CREATE INDEX llm_usage_by_time ON llm_usage (at);

        -- personality | system | trigger_style, one row per version. Nothing
        -- is ever overwritten: a revert is a new version with the old text,
        -- so it can itself be reverted.
        CREATE TABLE llm_documents (
            guild_id  INTEGER NOT NULL,
            kind      TEXT    NOT NULL,
            version   INTEGER NOT NULL,
            content   TEXT    NOT NULL,
            edited_by INTEGER NOT NULL,
            edited_at INTEGER NOT NULL,
            note      TEXT,
            PRIMARY KEY (guild_id, kind, version)
        ) WITHOUT ROWID;

        -- What the model chose to remember. subject_user_id is who it is
        -- about, NULL for the server in general; created_by is whom the model
        -- was answering when it wrote it.
        CREATE TABLE llm_memory (
            id              INTEGER PRIMARY KEY,
            guild_id        INTEGER NOT NULL,
            subject_user_id INTEGER,
            content         TEXT    NOT NULL,
            created_by      INTEGER,
            created_at      INTEGER NOT NULL
        );

        CREATE INDEX llm_memory_by_subject ON llm_memory (guild_id, subject_user_id);

        -- Full-text search over it, kept in step by the triggers below.
        CREATE VIRTUAL TABLE llm_memory_search USING fts5 (content, content = 'llm_memory', content_rowid = 'id');

        CREATE TRIGGER llm_memory_added AFTER INSERT ON llm_memory BEGIN
            INSERT INTO llm_memory_search (rowid, content) VALUES (new.id, new.content);
        END;
        CREATE TRIGGER llm_memory_removed AFTER DELETE ON llm_memory BEGIN
            INSERT INTO llm_memory_search (llm_memory_search, rowid, content) VALUES ('delete', old.id, old.content);
        END;
        CREATE TRIGGER llm_memory_changed AFTER UPDATE ON llm_memory BEGIN
            INSERT INTO llm_memory_search (llm_memory_search, rowid, content) VALUES ('delete', old.id, old.content);
            INSERT INTO llm_memory_search (rowid, content) VALUES (new.id, new.content);
        END;

        -- Who the model does not answer here: kind is user | role.
        CREATE TABLE llm_blacklist (
            guild_id  INTEGER NOT NULL,
            kind      TEXT    NOT NULL,
            target_id INTEGER NOT NULL,
            PRIMARY KEY (guild_id, kind, target_id)
        ) WITHOUT ROWID;

        -- Advanced triggers: a pattern, as the simple triggers match them,
        -- and a line telling the model what to say about it. probability is
        -- 0 to 1; the cooldown is per channel.
        CREATE TABLE llm_triggers (
            id             INTEGER PRIMARY KEY,
            guild_id       INTEGER NOT NULL,
            pattern        TEXT    NOT NULL,
            match_mode     TEXT    NOT NULL,
            context_prompt TEXT    NOT NULL,
            probability    REAL    NOT NULL,
            cooldown_s     INTEGER NOT NULL,
            enabled        INTEGER NOT NULL DEFAULT 1,
            created_by     INTEGER NOT NULL
        );

        CREATE INDEX llm_triggers_by_guild ON llm_triggers (guild_id);

        -- What the language model calls each person, in place of their
        -- Discord id and their name (src/modules/llm/docs/Language_Model.md 3.8).
        -- Random, one per person per server, and kept, so memories that name
        -- someone by alias still mean them later.
        CREATE TABLE llm_aliases (
            guild_id INTEGER NOT NULL,
            user_id  INTEGER NOT NULL,
            alias    TEXT    NOT NULL,

            -- What they were last seen called here, to put back into a reply
            -- when the bot's cache does not know them.
            name     TEXT    NOT NULL DEFAULT '',
            username TEXT    NOT NULL DEFAULT '',

            PRIMARY KEY (guild_id, user_id),
            UNIQUE (guild_id, alias)
        ) WITHOUT ROWID;
     )sql"},
    {.version = 2, .name = "personas", .sql = R"sql(
        -- Someone else the model answers as, posting through a webhook
        -- (src/modules/llm/docs/Language_Model.md 2.11). Its documents are
        -- llm_documents rows of kind persona.<id>.system and
        -- persona.<id>.personality. model is NULL for the server's.
        CREATE TABLE llm_personas (
            id         INTEGER PRIMARY KEY,
            guild_id   INTEGER NOT NULL,
            name       TEXT    NOT NULL COLLATE NOCASE,
            avatar_url TEXT    NOT NULL DEFAULT '',
            model      TEXT,
            enabled    INTEGER NOT NULL DEFAULT 1,
            created_by INTEGER NOT NULL,
            created_at INTEGER NOT NULL,     -- Unix seconds
            UNIQUE (guild_id, name)
        );

        -- What each persona posted, so a reply to one of its messages is a
        -- reply to it, and a transcript shows it by name.
        CREATE TABLE llm_persona_posts (
            message_id INTEGER PRIMARY KEY,
            persona_id INTEGER NOT NULL,
            guild_id   INTEGER NOT NULL,
            channel_id INTEGER NOT NULL,
            posted_at  INTEGER NOT NULL       -- Unix seconds
        ) WITHOUT ROWID;

        CREATE INDEX llm_persona_posts_by_persona ON llm_persona_posts (persona_id);

        -- An advanced trigger a persona answers; NULL is LatiBot's.
        ALTER TABLE llm_triggers ADD COLUMN persona_id INTEGER;

        -- Which persona a call was made for; NULL is LatiBot.
        ALTER TABLE llm_usage ADD COLUMN persona_id INTEGER;
     )sql"},
    {.version = 3, .name = "advanced triggers that answer bots", .sql = R"sql(
        -- Whether a bot's message sets the trigger off too: an allowed bot,
        -- LatiBot itself, or a persona, though never whoever answers it
        -- (src/modules/llm/docs/Language_Model.md 2.6). Off, as before.
        ALTER TABLE llm_triggers ADD COLUMN respond_to_bots INTEGER NOT NULL DEFAULT 0;
     )sql"},
    {.version = 4, .name = "names the model never sees", .sql = R"sql(
        -- More names a person goes by, set with /llm names, hidden behind
        -- their alias as their Discord names are
        -- (src/modules/llm/docs/Language_Model.md 3.8). A name stands for
        -- one person in a server, whatever its case.
        CREATE TABLE llm_alias_names (
            guild_id INTEGER NOT NULL,
            name     TEXT    NOT NULL COLLATE NOCASE,
            user_id  INTEGER NOT NULL,
            PRIMARY KEY (guild_id, name)
        ) WITHOUT ROWID;
     )sql"},
    {.version = 5, .name = "personal memories", .sql = R"sql(
        -- Whose a memory is (src/modules/llm/docs/Language_Model.md 3.4):
        -- NULL is shared by LatiBot and every persona, 0 is LatiBot's own,
        -- and a persona's id that persona's. What was saved before is shared.
        ALTER TABLE llm_memory ADD COLUMN owner INTEGER;
     )sql"},
    {.version = 6, .name = "reminders", .sql = R"sql(
        -- What the model was asked to say later, with set_reminder
        -- (src/modules/llm/docs/Language_Model.md 3.4): posted in the channel
        -- when due, by LatiBot or the persona that set it (persona_id 0 is
        -- LatiBot), mentioning user_id. due_at is Unix seconds.
        CREATE TABLE llm_reminders (
            id         INTEGER PRIMARY KEY,
            guild_id   INTEGER NOT NULL,
            channel_id INTEGER NOT NULL,
            user_id    INTEGER NOT NULL,
            set_by     INTEGER NOT NULL,
            persona_id INTEGER NOT NULL DEFAULT 0,
            due_at     INTEGER NOT NULL,
            text       TEXT    NOT NULL
        );

        CREATE INDEX llm_reminders_by_time ON llm_reminders (due_at);
     )sql"},
    {.version = 7, .name = "personas that talk to the others", .sql = R"sql(
        -- Whether a persona may message LatiBot and the other personas with
        -- talk_to, and be messaged by them, and whether LatiBot answers it
        -- by name (src/modules/llm/docs/Language_Model.md 2.11). Off.
        ALTER TABLE llm_personas ADD COLUMN talks INTEGER NOT NULL DEFAULT 0;
     )sql"},
    {.version = 8, .name = "personas that speak", .sql = R"sql(
        -- The voice a persona's replies are spoken in, in a voice session
        -- (src/modules/llm/docs/Language_Model.md 2.11). NULL is the
        -- default voice.
        ALTER TABLE llm_personas ADD COLUMN voice TEXT;
     )sql"},
}};

constexpr std::string_view module_name = "llm";

/// How often due reminders are looked for: they arrive within this of when
/// they were set for.
constexpr std::chrono::seconds reminder_tick{30};

/// The module, and the model_replies capability it offers: how the
/// triggers module has the model answer a trigger
/// (src/modules/triggers/docs/Triggers.md §2.6).
class llm_module final : public modules::module, public capabilities::model_replies {
public:
    explicit llm_module(modules::host& bot)
        : bot_(&bot),
          section_(read_section(bot)),
          keys_(keys_from_environment()),
          usage_(bot.database()),
          documents_(bot.database()),
          memories_(bot.database()),
          aliases_(bot.database()),
          blacklist_(bot.database()),
          personas_(bot.database()),
          reminders_(bot.database()),
          windows_(bot.clock()),
          activity_(bot.clock()),
          anthropic_(keys_.anthropic ? std::make_unique<anthropic_provider>(bot.http(), *keys_.anthropic) : nullptr),
          openai_(keys_.openai ? std::make_unique<openai_provider>(bot.http(), *keys_.openai) : nullptr),
          panels_(services()) {}

    [[nodiscard]] auto name() const -> std::string_view override { return module_name; }
    [[nodiscard]] auto schema() const -> std::span<const db::migration> override { return llm_steps; }

    /// Where the other modules add their tools, in their own start
    /// (src/modules/llm/docs/Language_Model.md §3.4).
    auto offer(modules::capability_registry& offered) -> void override {
        module_tools_ = std::make_unique<module_tools>(tools_, bot_->gateway(),
                                                       [this](dpp::message message, std::int64_t persona, dpp::snowflake guild) {
                                                           return post_as(std::move(message), persona, guild);
                                                       });
        offered.offer<capabilities::model_tools>(*module_tools_, module_name);
        offered.offer<capabilities::model_replies>(*this, module_name);
    }

    [[nodiscard]] auto personas(dpp::snowflake guild) const -> std::vector<capabilities::persona_name> override {
        std::vector<capabilities::persona_name> names;
        for (const persona& each : personas_.for_guild(guild)) {
            names.push_back({.id = each.id, .name = each.name, .enabled = each.enabled});
        }
        return names;
    }

    [[nodiscard]] auto own_writer(const events::incoming_message& message) const -> std::optional<std::int64_t> override {
        if (stage_ == nullptr) return std::nullopt;
        const auto writer = stage_->own_writer_of(message);
        if (!writer) return std::nullopt;
        // talk_to's message is for its target, which is answering it already.
        if (handoffs_.expects(message.channel_id, message.content)) {
            util::log().trace("triggers: message {} was sent with talk_to; it sets off nothing", message.message_id);
            return std::nullopt;
        }
        return writer->persona_id;
    }

    [[nodiscard]] auto addresses(const events::incoming_message& message) const -> bool override {
        return stage_ != nullptr && stage_->addresses(message);
    }

    [[nodiscard]] auto replied_to(const events::incoming_message& message) const -> std::optional<std::int64_t> override {
        return stage_ == nullptr ? std::nullopt : stage_->replied_to(message);
    }

    [[nodiscard]] auto answer(const events::incoming_message& message, const capabilities::model_trigger& fired)
        -> std::vector<events::action> override {
        std::vector<events::action> actions;
        if (stage_ == nullptr) return actions;
        for (auto& step : stage_->trigger_ask(message, fired).actions) {
            if (auto* ask = std::get_if<ask_llm>(&step)) {
                actions.emplace_back(
                    events::background_task{.what = std::format("answering trigger {} with the language model", fired.trigger_id),
                                            .run = [this, ask = std::move(*ask)]() mutable { return answer(std::move(ask)); }});
            } else if (auto* notice = std::get_if<events::send_message>(&step)) {
                actions.emplace_back(std::move(*notice));
            }
        }
        return actions;
    }

    /// The triggers module calls this in its start, which may come before
    /// this module's, where the stage is made.
    auto take_over_answering() -> void override {
        handed_over_ = true;
        if (stage_ != nullptr) stage_->hand_over();
        util::log().info("the triggers decide when the language model answers; it joins in on its own only in conversation mode");
    }

    auto start(modules::host& bot) -> void override {
        // The keys are a sign-in, and never logged; the log channel masks
        // them in case something ever does.
        if (keys_.anthropic) bot.secret(*keys_.anthropic);
        if (keys_.openai) bot.secret(*keys_.openai);

        // The model's memory, as tools it can call
        // (src/modules/llm/docs/Language_Model.md §3.4).
        add_memory_tools(tools_, memories_);

        // Info: a missing key is the whole reason the model would never
        // answer, and the log is where that question gets asked.
        if (anthropic_ == nullptr && openai_ == nullptr) {
            util::log().info("the language model is off everywhere: neither ANTHROPIC_API_KEY nor OPENAI_API_KEY is set");
        } else {
            util::log().info("the language model can use {}{}{}; {} by default, capped at ${:.2f} a day and ${:.2f} a month",
                             anthropic_ != nullptr ? "Anthropic" : "", anthropic_ != nullptr && openai_ != nullptr ? " and " : "",
                             openai_ != nullptr ? "OpenAI" : "", section_.model, section_.spend_cap_daily_usd,
                             section_.spend_cap_monthly_usd);
        }

        // Spoken replies, when DECtalk is built in; null otherwise, and then
        // the model never speaks (docs/modules/Module_Plan_Final.md §5.3).
        speech_ = bot.capabilities().find<capabilities::speech>();
        auto* speech = speech_;
        util::log().debug("the language model {}", speech != nullptr ? "speaks in voice channels with a session" : "never speaks");

        // Replies to link replacements left alone, when links is built in.
        const auto* replacements = bot.capabilities().find<capabilities::link_replacements>();

        // Personas post through a webhook in each channel, whose token is a
        // sign-in like the keys (src/modules/llm/docs/Language_Model.md §3.9).
        webhooks_ = std::make_unique<persona_webhooks>(
            bot.gateway(), [this] { return bot_->me().id; }, [this](std::string token) { bot_->secret(std::move(token)); });
        bot.permission(dpp::p_manage_webhooks, "posting as the language model's personas");

        // What the model may look up and do in Discord
        // (src/modules/llm/docs/Language_Model.md §3.4). Which a server allows
        // is its `/llm tools`.
        discord_tools_ =
            discord_tool_services{.discord = &bot.gateway(),
                                  .nicknames = bot.capabilities().find<capabilities::nickname_changes>(),
                                  .status = bot.capabilities().find<capabilities::bot_status>(),
                                  .reminders = &reminders_,
                                  .trusted =
                                      [this](dpp::snowflake guild) {
                                          const auto& trusted = bot_->bootstrap().trusted_guilds;
                                          return std::ranges::find(trusted, guild) != trusted.end();
                                      },
                                  .bot_id = [this] { return bot_->me().id; },
                                  .post = [this](dpp::message message, std::int64_t persona,
                                                 dpp::snowflake guild) { return post_as(std::move(message), persona, guild); }};
        add_discord_tools(tools_, discord_tools_);
        add_bot_tools(*module_tools_,
                      {.discord = &bot.gateway(),
                       .gateway_ping =
                           [this] {
                               const auto& shards = bot_->cluster().get_shards();
                               if (shards.empty()) return std::chrono::milliseconds{0};
                               return std::chrono::milliseconds{static_cast<std::int64_t>(shards.begin()->second->websocket_ping * 1000.0)};
                           },
                       .server_count = [] { return dpp::get_guild_count(); },
                       .started_at = std::chrono::floor<std::chrono::seconds>(bot.clock().now())});

        // LatiBot and the personas that talk message each other with it
        // (src/modules/llm/docs/Language_Model.md §2.11).
        add_talk_tool(
            tools_,
            talk_services{
                .personas = &personas_,
                .expected = &handoffs_,
                .claim_turn = [this](dpp::snowflake guild, dpp::snowflake channel) { return stage_->claim_bot_turn(guild, channel); },
                .post = [this](dpp::message message, std::int64_t persona,
                               dpp::snowflake guild) { return post_as(std::move(message), persona, guild); },
                .hand_off = [this](ask_llm ask) { bot_->detach(answer(std::move(ask)), "answering a message from another model"); }});
        bot.permission(dpp::p_manage_nicknames, "the language model's set_nickname tool");
        bot.permission(dpp::p_add_reactions, "the language model's add_reaction tool");
        bot.permission(dpp::p_manage_messages, "the language model's pin_message tool");
        bot.every(reminder_tick, "the reminder tick", [this] {
            bot_->detach(deliver_reminders(discord_tools_, std::chrono::floor<std::chrono::seconds>(bot_->clock().now())),
                         "posting reminders");
        });

        const auto me = [this] { return bot_identity{.id = bot_->me().id, .name = bot_->me().username}; };
        responder_ = std::make_unique<responder>(
            responder_services{.discord = &bot.gateway(),
                               .clock = &bot.clock(),
                               .settings = &bot.settings(),
                               .section = &section_,
                               .documents = &documents_,
                               .memories = &memories_,
                               .usage = &usage_,
                               .tools = &tools_,
                               .aliases = &aliases_,
                               .provider_for = [this](provider_kind kind) { return provider_for(kind); },
                               .speech = speech,
                               .personas = &personas_,
                               .webhooks = webhooks_.get(),
                               .allowed_tools =
                                   [this](dpp::snowflake guild, std::int64_t persona) {
                                       const auto who = persona == 0 ? std::nullopt : personas_.find(persona, guild);
                                       return allowed_tools(tools_, bot_->settings(), guild, persona, persona == 0 || (who && who->talks));
                                   }},
            me);
        stage_ = std::make_unique<llm_stage>(
            stage_services{
                .settings = &bot.settings(),
                .section = &section_,
                .blacklist = &blacklist_,
                .usage = &usage_,
                .personas = &personas_,
                .speech = speech,
                .replacements = replacements,
                .windows = &windows_,
                .activity = &activity_,
                .has_provider = [this](provider_kind kind) { return provider_for(kind) != nullptr; },
                .me = me,
                .persona_webhook = [this](dpp::snowflake id) { return webhooks_->owns(id); },
                .handed_off = [this](dpp::snowflake channel, std::string_view content) { return handoffs_.take(channel, content); }},
            bot.clock());
        if (handed_over_) stage_->hand_over();

        bot.slash_commands().add(std::make_unique<commands::llm_command>(services()));
        bot.slash_commands().add(std::make_unique<commands::memory_command>(services()));
        bot.panels().add(panels_,
                         {commands::llm_settings_view, commands::llm_settings_pick_view, commands::llm_settings_form_view,
                          commands::llm_switch_view, commands::llm_document_form_view, commands::memory_list_view,
                          commands::llm_conversation_view, commands::llm_conversation_end_view},
                         module_name);

        // Conversation mode waits for people to finish typing
        // (src/modules/llm/docs/Language_Model.md §2.10). Not privileged.
        // The bot's own typing, while it thinks, is not someone else's.
        bot.intents(dpp::i_guild_message_typing);
        bot.listen(bot.cluster().on_typing_start, "llm: who is typing", [this](const dpp::typing_start_t& event) {
            if (event.user_id == bot_->me().id) return;
            util::log().trace("llm: {} started typing in channel {}", event.user_id, event.typing_channel.id);
            activity_.started_typing(event.typing_channel.id, event.user_id);
        });

        // Last: it consumes what it answers, and a simple trigger's reply
        // before it keeps an advanced trigger quiet
        // (src/core/docs/Message_Pipeline.md §2.2). It hears LatiBot's own
        // messages and its personas', which can set off each other's
        // advanced triggers (src/modules/llm/docs/Language_Model.md §2.11).
        bot.add_stage(
            events::stage_order::model, "language model",
            events::carried_out_by<ask_llm>([this](const events::incoming_message& message) { return (*stage_)(message); },
                                            "answering with the language model", [this](ask_llm ask) { return answer(std::move(ask)); }),
            events::hears::own_too);
    }

private:
    /// The section, refused when the bot could not keep the model's spending
    /// in check with it: that stops startup, as a bad config.json key does,
    /// before anything connects.
    static auto read_section(modules::host& bot) -> llm_config {
        llm_config read = llm_section().read(bot.section(module_name));
        check_config(read);
        return read;
    }

    /// The provider that serves a kind of model, or null without its key.
    [[nodiscard]] auto provider_for(provider_kind kind) const -> provider* {
        return kind == provider_kind::openai ? openai_.get() : anthropic_.get();
    }

    /// Everything `/llm`, `/memory` and their panels work with.
    [[nodiscard]] auto services() -> commands::llm_command_services {
        return {.settings = &bot_->settings(),
                .section = &section_,
                .documents = &documents_,
                .blacklist = &blacklist_,
                .personas = &personas_,
                .memories = &memories_,
                .aliases = &aliases_,
                .usage = &usage_,
                .tools = &tools_,
                .speech = speech_,
                .http = &bot_->http(),
                .clock = &bot_->clock(),
                .windows = &windows_,
                .has_provider = [this](provider_kind kind) { return provider_for(kind) != nullptr; }};
    }

    /// Waits out any pacing, or anyone typing, asks the check when it has
    /// to agree first, then has the model answer
    /// (src/modules/llm/docs/Language_Model.md).
    auto answer(ask_llm ask) -> dpp::task<void> {
        util::log().trace("llm: answering message {} in channel {} ({}{})", ask.message_id, ask.channel_id, to_string(ask.how),
                          ask.check_first ? ", check first" : "");

        // Bot-to-bot pacing (src/modules/llm/docs/Language_Model.md §2.7). The turn
        // was claimed when the stage decided, so the wait only spaces it out.
        if (ask.wait > std::chrono::seconds::zero()) {
            util::log().trace("llm: pacing message {}: waiting {}", ask.message_id, ask.wait);
            co_await bot_->cluster().co_sleep(static_cast<std::uint64_t>(ask.wait.count()));
        }

        // Unaddressed, it lets people finish, and answers only their latest
        // (src/modules/llm/docs/Language_Model.md §2.10).
        const bool unprompted = ask.how == approach::named || ask.how == approach::joined_in;
        if (unprompted) {
            co_await wait_for_typing(ask);
            if (!activity_.is_latest(ask.channel_id, ask.author_id, ask.message_id)) {
                util::log().debug("not checking message {} in channel {}: its author has said more since", ask.message_id, ask.channel_id);
                co_return;
            }
        }

        if (ask.check_first) {
            const check_report checked = co_await responder_->check(ask);
            if (!checked.yes) {
                util::log().trace("llm: message {} left alone: the check said no{}", ask.message_id,
                                  checked.failure.empty() ? "" : " (it failed)");
                co_return;
            }
            if (!stage_->claim_reply(ask)) {
                util::log().trace("llm: message {} left alone: the check said yes, but the rate limits are used up", ask.message_id);
                co_return;
            }
        }

        const answer_report report = co_await responder_->answer(ask);
        if (report.posted.empty()) {
            util::log().trace("llm: nothing posted for message {}: {}", ask.message_id,
                              report.failure.empty() ? "no reason given" : report.failure);
            co_return;
        }
        // Each speaker has its own conversation, LatiBot and every persona
        // (src/modules/llm/docs/Language_Model.md §2.11).
        if (ask.how == approach::joined_in) {
            windows_.joined_in(ask.channel_id, ask.persona_id, ask.guild_id);
            util::log().trace("llm: the conversation in channel {} goes on{}", ask.channel_id, with_whom(ask));
        } else if (spoke_to_bot(ask)) {
            windows_.opened(ask.channel_id, ask.persona_id, ask.guild_id);
            util::log().trace("llm: a conversation is open in channel {}{}", ask.channel_id, with_whom(ask));
        }
        // What it was given, for /llm conversation view; kept only while the
        // conversation is. A trigger's comment is no part of it.
        if (ask.how == approach::joined_in || spoke_to_bot(ask)) windows_.remember(ask.channel_id, ask.persona_id, report.sent);
    }

    /// Posts as LatiBot, `persona` 0, or as a persona through its webhook;
    /// as LatiBot when the persona is gone.
    auto post_as(dpp::message message, std::int64_t persona, dpp::snowflake guild) -> dpp::task<ports::result<dpp::message>> {
        if (persona != 0 && webhooks_ != nullptr) {
            if (const auto who = personas_.find(persona, guild)) {
                const dpp::snowflake channel = message.channel_id;
                auto posted = co_await webhooks_->post(channel, std::move(message), who->name, who->avatar_url);
                if (posted.has_value()) {
                    personas_.record_post(posted.value().id, who->id, guild, channel,
                                          std::chrono::floor<std::chrono::seconds>(bot_->clock().now()));
                }
                co_return posted;
            }
        }
        co_return co_await bot_->gateway().send_message(std::move(message));
    }

    /// Who a conversation is with, for the log: nothing for LatiBot.
    static auto with_whom(const ask_llm& ask) -> std::string {
        return ask.persona_id == 0 ? std::string{} : std::format(", with persona {}", ask.persona_id);
    }

    /// Waits while anyone in the channel is typing, a second at a time, up
    /// to the guild's `llm_conversation_typing`.
    auto wait_for_typing(const ask_llm& ask) -> dpp::task<void> {
        const llm_settings settings = load_llm_settings(bot_->settings(), ask.guild_id, section_);
        std::chrono::seconds waited{0};
        for (; waited < settings.conversation.typing_wait && activity_.anyone_typing(ask.channel_id); waited += std::chrono::seconds{1}) {
            co_await bot_->cluster().co_sleep(1);
        }
        if (waited > std::chrono::seconds::zero()) {
            util::log().trace("llm: waited {} for typing to stop in channel {}{}", waited, ask.channel_id,
                              activity_.anyone_typing(ask.channel_id) ? ", and gave up" : "");
        }
    }

    modules::host* bot_;
    llm_config section_;
    provider_keys keys_;
    usage_store usage_;
    document_store documents_;
    memory_store memories_;
    alias_store aliases_;
    blacklist_store blacklist_;
    persona_store personas_;
    reminder_store reminders_;
    discord_tool_services discord_tools_;
    handoffs handoffs_;
    conversation_windows windows_;
    channel_activity activity_;
    tool_registry tools_;
    // A provider exists only when its key is set; the stage and the commands
    // ask `provider_for` rather than assume.
    std::unique_ptr<provider> anthropic_;
    std::unique_ptr<provider> openai_;
    commands::llm_panels panels_;
    // Null without DECtalk; looked up in start.
    capabilities::speech* speech_ = nullptr;
    // Made in offer, before any module's start adds to it.
    std::unique_ptr<module_tools> module_tools_;
    // Made in start, once the speech capability can be looked up.
    std::unique_ptr<persona_webhooks> webhooks_;
    std::unique_ptr<responder> responder_;
    std::unique_ptr<llm_stage> stage_;
    // Whether the triggers module took over deciding when the model answers.
    bool handed_over_ = false;
};

} // namespace

auto llm_schema() noexcept -> db::module_schema {
    return {.module = module_name, .steps = llm_steps};
}

auto make_module(modules::host& bot) -> std::unique_ptr<modules::module> {
    return std::make_unique<llm_module>(bot);
}

auto config_defaults() -> nlohmann::ordered_json {
    return llm_section().defaults();
}

} // namespace latibot::llm
