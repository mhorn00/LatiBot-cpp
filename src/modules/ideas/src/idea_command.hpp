#pragma once

#include "core/commands/registry.hpp"
#include "core/ui/paginator.hpp"
#include "ideas.hpp"

#include <dpp/appcommand.h>
#include <dpp/message.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::ports {
class clock;
}

namespace latibot::commands {

/// How many ideas one page of `/ideas list` shows.
inline constexpr std::size_t ideas_per_page = 10;

/// The view name the list's ◀ / ▶ buttons carry; their argument is the
/// filter's name.
inline constexpr std::string_view ideas_list_view = "ideas";

/// What a note is set to, to clear it: `/ideas edit` takes a note, and an
/// empty option is no option at all to Discord.
inline constexpr std::string_view clear_note = "-";

/// The idea an `idea` option names: its number, as autocomplete fills it in,
/// with or without a "#". Nothing for anything else.
[[nodiscard]] auto parse_idea_id(std::string_view typed) -> std::optional<std::int64_t>;

/// One idea as the list shows it: its number, its status unless the list
/// shows only one, the start of its text, and who suggested it when.
[[nodiscard]] auto describe_idea_line(const events::idea& shown, bool with_status) -> std::string;

/// One page of `/ideas list`, with its ◀ / ▶ row.
[[nodiscard]] auto render_idea_list(std::span<const events::idea> ideas, const events::idea_counts& counts, events::idea_filter filter,
                                    int page) -> dpp::message;

/// `/ideas show`: the whole idea, its note, who and when.
[[nodiscard]] auto render_idea(const events::idea& shown) -> std::string;

/// `/ideas export`: the ideas as a Markdown file, to read outside Discord or
/// hand to whoever is working on the bot.
[[nodiscard]] auto export_ideas(std::span<const events::idea> ideas, events::idea_filter filter, std::string_view server,
                                std::chrono::sys_seconds now) -> std::string;

/// The autocomplete choices for an `idea` option: those whose number starts
/// with what was typed, then those whose text has it, newest first, at most
/// twenty-five.
[[nodiscard]] auto idea_choices(std::span<const events::idea> ideas, std::string_view typed) -> std::vector<dpp::command_option_choice>;

/// `/idea`: anybody suggests something (src/modules/ideas/docs/Ideas.md §2.1).
class idea_command final : public command {
public:
    idea_command(events::idea_store& store, ports::clock& clock);

    [[nodiscard]] auto info() const -> const command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;

private:
    command_info info_;
    events::idea_store* store_;
    ports::clock* clock_;
};

/// `/ideas list | show | mark | edit | remove | export`: the admins read and
/// sort them (src/modules/ideas/docs/Ideas.md §2.2).
class ideas_command final : public command {
public:
    ideas_command(events::idea_store& store, ports::clock& clock);

    [[nodiscard]] auto info() const -> const command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;
    auto autocomplete(const dpp::autocomplete_t& event) const -> void override;

private:
    auto list(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto show(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto mark(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto edit(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto remove(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto export_file(const dpp::slashcommand_t& event) -> dpp::task<void>;

    /// The idea the `idea` option names here, or what to say instead.
    struct lookup {
        std::optional<events::idea> found;
        std::string problem;
    };
    [[nodiscard]] auto named(const dpp::slashcommand_t& event) const -> lookup;

    command_info info_;
    events::idea_store* store_;
    ports::clock* clock_;
};

/// The list's ◀ / ▶ buttons.
class ideas_panel {
public:
    explicit ideas_panel(events::idea_store& store) : store_(&store) {}

    auto on_component(const dpp::interaction_create_t& event, const ui::page_state& state, const std::string& chosen) -> bool;

private:
    events::idea_store* store_;
};

} // namespace latibot::commands
