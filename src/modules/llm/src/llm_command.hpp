#pragma once

#include "conversation.hpp"
#include "core/commands/registry.hpp"
#include "core/ui/paginator.hpp"
#include "documents.hpp"
#include "llm_config.hpp"
#include "memory.hpp"
#include "models.hpp"
#include "personas.hpp"
#include "settings.hpp"
#include "spend.hpp"
#include "tools.hpp"

#include <dpp/appcommand.h>
#include <dpp/dispatcher.h>
#include <dpp/message.h>
#include <dpp/snowflake.h>

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace latibot::capabilities {
class speech;
}

namespace latibot::config {
class guild_settings;
} // namespace latibot::config

namespace latibot::llm {
class alias_store;
class blacklist_store;
class document_store;
class memory_store;
class usage_store;
} // namespace latibot::llm

namespace latibot::ports {
class clock;
class http_client;
} // namespace latibot::ports

namespace latibot::commands {

// --------------------------------------------------------------------------
// Decisions and rendering
// --------------------------------------------------------------------------

/// Whether someone may edit the personality: anyone with Manage Server, or
/// anyone holding the guild's personality role. The role is @everyone, the
/// guild's own id, until an admin narrows it
/// (src/modules/llm/docs/Language_Model.md §3.5).
[[nodiscard]] auto may_edit_personality(bool manages_server, dpp::snowflake guild, dpp::snowflake editor_role,
                                        std::span<const dpp::snowflake> roles) -> bool;

/// Where spending stands, and what this guild's model is set to: `/llm status`.
struct llm_overview {
    bool enabled = false;
    /// Conversation mode (src/modules/llm/docs/Language_Model.md §2.10).
    bool conversation = false;
    std::string model;
    bool has_key = false;
    llm::spend_status spend;
    llm::spend_caps caps;
    double guild_this_month = 0;
};

[[nodiscard]] auto render_llm_status(const llm_overview& overview) -> std::string;

/// A document as the commands show it: which one, and for a persona's,
/// whose (src/modules/llm/docs/Language_Model.md §2.11).
struct document_target {
    llm::document_ref ref;

    /// The persona's name, for one of a persona's documents.
    std::string persona_name;

    // Implicit, so that a kind on its own names the server's document.
    // NOLINTNEXTLINE(google-explicit-constructor, hicpp-explicit-conversions)
    document_target(llm::document_kind kind) : ref(kind) {}
    document_target(llm::document_ref document, std::string name) : ref(document), persona_name(std::move(name)) {}
};

/// What a document is called in replies: "the personality", "Claude's
/// system instructions".
[[nodiscard]] auto document_label(const document_target& target) -> std::string;

/// A document cut into the parts a form holds: at most five of 4000
/// characters each, split between lines where possible. Nothing when it
/// will not fit, which is when an attachment is the way to edit it.
[[nodiscard]] auto document_parts(std::string_view text) -> std::optional<std::vector<std::string>>;

/// The parts a form sent back, as one document again: the non-empty ones,
/// joined with the line break they were split at.
[[nodiscard]] auto join_document_parts(std::span<const std::string> parts) -> std::string;

/// The form that edits a document, pre-filled. Nothing when it is too long
/// for one.
[[nodiscard]] auto document_form(const document_target& target, std::string_view current) -> std::optional<dpp::interaction_modal_response>;

/// What a document says, for `view`: in a code block when it fits in a
/// message, and as a file when it does not.
[[nodiscard]] auto render_document(const document_target& target, const llm::document_version& shown, bool is_default) -> dpp::message;

/// The versions, newest first, for `history`.
[[nodiscard]] auto render_history(const document_target& target, std::span<const llm::document_version> versions) -> std::string;

/// "saved as version 3 (about 250 tokens)", with a warning when a document
/// has grown expensive to send with every message
/// (src/modules/llm/docs/Language_Model.md §3.5).
[[nodiscard]] auto describe_saved(const document_target& target, int version, std::string_view content) -> std::string;

/// `/llm persona list`: every persona here, on or off.
[[nodiscard]] auto render_personas(std::span<const llm::persona> personas) -> std::string;

/// `/llm persona view`: one persona and what it spent this month; and its
/// voice, when the bot `speaks`.
[[nodiscard]] auto render_persona(const llm::persona& who, std::string_view server_model, double spent_this_month, bool speaks = false)
    -> std::string;

/// The voice called `wanted` among `voices`, ignoring case, as `voices`
/// spells it; nothing when there is none.
[[nodiscard]] auto find_voice(std::span<const std::string> voices, std::string_view wanted) -> std::optional<std::string>;

/// The settings panel (src/modules/llm/docs/Language_Model.md §2.9): every value, a
/// menu that opens a group's form, and the switches for the model and for
/// conversation mode.
[[nodiscard]] auto render_llm_settings(const std::map<std::string, std::int64_t, std::less<>>& values, bool enabled, bool conversation)
    -> dpp::message;

/// The form for one group of settings, filled with what they are now.
/// Nothing for a group that does not exist.
[[nodiscard]] auto llm_settings_form(std::string_view group, const std::map<std::string, std::int64_t, std::less<>>& values)
    -> std::optional<dpp::interaction_modal_response>;

/// What a group's form sent, as the values to store. Every field has to be
/// valid or nothing is stored, and the reason names the first that is not,
/// with its range (src/modules/llm/docs/Language_Model.md §2.9).
[[nodiscard]] auto read_llm_settings_form(std::string_view group, const std::map<std::string, std::string, std::less<>>& fields)
    -> std::variant<std::vector<std::pair<std::string_view, std::int64_t>>, std::string>;

/// One page of `/memory list`: whose, or everyone's when `subject` is empty.
/// A personal memory says whose it is, by `owners`, persona ids to names.
[[nodiscard]] auto render_memories(std::span<const llm::memory> memories, std::size_t total, int page,
                                   std::optional<dpp::snowflake> subject, const std::map<std::int64_t, std::string>& owners = {})
    -> dpp::message;

/// How many memories one page shows.
inline constexpr std::size_t memories_per_page = 10;

// --------------------------------------------------------------------------
// Open conversations (src/modules/llm/docs/Language_Model.md §2.10)
// --------------------------------------------------------------------------

/// A conversation as its `session` option and buttons carry it:
/// "<channel>:<persona>", the persona 0 for LatiBot.
[[nodiscard]] auto session_key(dpp::snowflake channel, std::int64_t persona) -> std::string;

/// The inverse; nothing for text that is not one.
[[nodiscard]] auto parse_session_key(std::string_view key) -> std::optional<std::pair<dpp::snowflake, std::int64_t>>;

/// The body of `/llm conversation list`: each conversation open here, whose
/// it is, where, and when it started, last replied and closes. `speakers`
/// names the personas by id.
[[nodiscard]] auto render_conversations(std::span<const llm::conversation_info> open, const std::map<std::int64_t, std::string>& speakers,
                                        const llm::conversation_rules& rules) -> std::string;

/// `/llm conversation view`: one conversation, the tail of the transcript
/// the model was last given and what it wrote, with the whole request
/// attached, and buttons to refresh it or end it. `speaker` is who is
/// talking, by name.
[[nodiscard]] auto render_conversation(const llm::conversation_info& open, std::string_view speaker, const llm::conversation_rules& rules)
    -> dpp::message;

/// The attachment: everything the model was given for its latest answer in
/// the conversation, as it was given, and what it wrote back.
[[nodiscard]] auto conversation_file(const llm::conversation_info& open, std::string_view speaker) -> std::string;

// The panels' views.
inline constexpr std::string_view llm_settings_view = "llmset";
inline constexpr std::string_view llm_settings_pick_view = "llmsetpick";
inline constexpr std::string_view llm_settings_form_view = "llmsetform";
inline constexpr std::string_view llm_switch_view = "llmswitch";
inline constexpr std::string_view llm_document_form_view = "llmdoc";
inline constexpr std::string_view memory_list_view = "memlist";
/// A conversation's Refresh and End buttons; the argument is its session key.
inline constexpr std::string_view llm_conversation_view = "llmconv";
inline constexpr std::string_view llm_conversation_end_view = "llmconvend";

// --------------------------------------------------------------------------
// Commands
// --------------------------------------------------------------------------

/// Everything `/llm` and `/memory` work with.
struct llm_command_services {
    config::guild_settings* settings = nullptr;
    /// config.json's llm section.
    const llm::llm_config* section = nullptr;
    llm::document_store* documents = nullptr;
    llm::blacklist_store* blacklist = nullptr;
    llm::persona_store* personas = nullptr;
    llm::memory_store* memories = nullptr;
    /// To show the people a memory names as mentions, not aliases, and for
    /// `/llm names`.
    llm::alias_store* aliases = nullptr;
    const llm::usage_store* usage = nullptr;

    /// The model's tools, for `/llm tools`.
    const llm::tool_registry* tools = nullptr;

    /// The voices a persona can speak in; null without DECtalk, and then
    /// `/llm persona` has no `voice`.
    const capabilities::speech* speech = nullptr;

    /// For documents attached as files.
    ports::http_client* http = nullptr;
    ports::clock* clock = nullptr;

    /// The open conversations, for `/llm conversation list | view | end`.
    /// Null: there are none to show.
    llm::conversation_windows* windows = nullptr;

    /// Whether a key is set for this provider.
    std::function<bool(llm::provider_kind)> has_provider;
};

/// `/llm`: the switch, the model, the settings panel, the documents and
/// the blacklist
/// (src/modules/llm/docs/Language_Model.md §2.9).
///
/// Open to everyone, since the personality is
/// (src/modules/llm/docs/Language_Model.md §2.9); everything that changes how the
/// model behaves for the whole server checks Manage Server itself, as default
/// permissions are per command (src/core/docs/Commands_and_Panels.md §2.1).
class llm_command final : public command {
public:
    explicit llm_command(llm_command_services services);

    [[nodiscard]] auto info() const -> const command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;

    /// Completes the persona options from this server's personas.
    auto autocomplete(const dpp::autocomplete_t& event) const -> void override;

private:
    /// The subcommands that need Manage Server, once that is checked.
    auto manage(const dpp::slashcommand_t& event, std::string_view path, std::string_view group, std::string_view action)
        -> dpp::task<void>;
    auto status(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto switch_to(const dpp::slashcommand_t& event, bool on) -> dpp::task<void>;
    auto switch_conversation(const dpp::slashcommand_t& event, bool on) -> dpp::task<void>;

    /// `/llm conversation list | view | end`: the conversations open here,
    /// what the model was given in one, and ending one by hand.
    auto conversations(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;

    /// The conversations the `session` option means: the one it names, or
    /// without it, those open in the channel the command was used in.
    [[nodiscard]] auto chosen_sessions(const dpp::slashcommand_t& event) const -> std::vector<llm::conversation_info>;

    /// Completes `session` with the conversations open here.
    auto complete_session(const dpp::autocomplete_t& event, std::string_view typed) const -> void;
    auto model(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto document(const dpp::slashcommand_t& event, const document_target& target, std::string_view action) -> dpp::task<void>;
    auto edit_document(const dpp::slashcommand_t& event, const document_target& target) -> dpp::task<void>;
    auto diff_document(const dpp::slashcommand_t& event, const document_target& target) -> dpp::task<void>;
    auto revert_document(const dpp::slashcommand_t& event, const document_target& target) -> dpp::task<void>;
    auto edit_from_file(const dpp::slashcommand_t& event, const document_target& target, dpp::snowflake attachment) -> dpp::task<void>;
    auto editors(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto blacklist(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;

    /// `/llm names add | remove | list` (src/modules/llm/docs/Language_Model.md
    /// §3.8).
    auto names(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;

    /// `/llm tools list | on | off` (src/modules/llm/docs/Language_Model.md
    /// §3.4).
    auto tools(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;

    /// `/llm persona …` (src/modules/llm/docs/Language_Model.md §2.11).
    /// `list`, `view` and reading a personality are open to everyone, and
    /// the rest needs Manage Server, as for LatiBot's own.
    auto persona(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;
    auto add_persona(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto edit_persona(const dpp::slashcommand_t& event, llm::persona who) -> dpp::task<void>;

    /// Sets `who`'s voice from the `voice` option, if given; why it cannot,
    /// or nothing.
    [[nodiscard]] auto choose_voice(const dpp::slashcommand_t& event, llm::persona& who) const -> std::optional<std::string>;

    /// The persona an option names, by name, in this server.
    [[nodiscard]] auto named_persona(const dpp::slashcommand_t& event, const char* option) const -> std::optional<llm::persona>;

    /// Whether the invoker may change the document, answering them if not.
    [[nodiscard]] auto may_change(const dpp::slashcommand_t& event, const document_target& target) const -> bool;

    command_info info_;
    llm_command_services services_;
};

/// The body of `/llm tools list`: each tool, on or off here, with the first
/// sentence of what it does.
[[nodiscard]] auto render_tools(const std::vector<llm::tool_definition>& tools, const std::set<std::string, std::less<>>& off)
    -> std::string;

/// The body of `/llm names list`: everyone with names set by hand here, or
/// only `only` when it is not 0.
[[nodiscard]] auto render_alias_names(const std::map<dpp::snowflake, std::vector<std::string>>& names, dpp::snowflake only) -> std::string;

/// `/memory list | forget | clear` (src/modules/llm/docs/Language_Model.md §2.4).
/// Admins see and remove everything; anyone else sees and removes what is
/// about them.
class memory_command final : public command {
public:
    explicit memory_command(llm_command_services services);

    [[nodiscard]] auto info() const -> const command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;

private:
    auto clear(const dpp::slashcommand_t& event, bool admin) -> dpp::task<void>;

    command_info info_;
    llm_command_services services_;
};

/// The settings panel's buttons and forms, the document form, and the
/// memory list's pages. Routes its own, as the voice lab does.
class llm_panels {
public:
    explicit llm_panels(llm_command_services services);

    /// The settings panel for `guild`, as `/llm settings` opens it.
    [[nodiscard]] auto settings_panel(dpp::snowflake guild) const -> dpp::message;

    /// False when the view is not one of these.
    auto on_component(const dpp::interaction_create_t& event, const ui::page_state& state, const std::string& chosen) -> bool;

    /// False when the form is not one of these.
    [[nodiscard]] auto on_form(const dpp::form_submit_t& event, const ui::page_state& state) const -> bool;

private:
    [[nodiscard]] auto values(dpp::snowflake guild) const -> std::map<std::string, std::int64_t, std::less<>>;

    /// The Refresh and End buttons under `/llm conversation view`.
    auto conversation_button(const dpp::interaction_create_t& event, const ui::page_state& state) const -> void;

    llm_command_services services_;
};

} // namespace latibot::commands
