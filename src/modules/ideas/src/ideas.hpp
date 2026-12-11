#pragma once

#include "core/db/schema_versions.hpp"

#include <dpp/snowflake.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::db {
class database;
}

namespace latibot::events {

/// The module's table, `ideas`, version 1 first
/// (docs/modules/Module_Plan_Final.md §7.1). Defined in module.cpp.
[[nodiscard]] auto ideas_schema() noexcept -> db::module_schema;

/// The longest idea `/idea` takes, and the longest note, in characters. Long
/// enough for a paragraph, short enough that a page of the list stays
/// readable once each is cut to its first line.
inline constexpr std::size_t idea_length_limit = 1000;
inline constexpr std::size_t idea_note_length_limit = 500;

/// Where an idea stands (src/modules/ideas/docs/Ideas.md §2.2).
enum class idea_status : std::uint8_t {
    /// Suggested, and nobody has looked at it yet.
    open,
    /// Worth doing, not yet done.
    planned,
    done,
    /// Looked at and not wanted. Kept rather than deleted, so the same idea
    /// suggested again can be answered with why.
    declined,
};

inline constexpr std::array<idea_status, 4> every_idea_status{idea_status::open, idea_status::planned, idea_status::done,
                                                              idea_status::declined};

/// "open", "planned", "done", "declined": how it is stored and typed.
[[nodiscard]] auto to_string(idea_status status) -> std::string_view;
[[nodiscard]] auto parse_idea_status(std::string_view text) -> std::optional<idea_status>;

/// Which ideas a list or an export shows.
enum class idea_filter : std::uint8_t {
    /// Open and planned: what still needs doing, which is what a list is for
    /// unless asked otherwise.
    active,
    open,
    planned,
    done,
    declined,
    all,
};

inline constexpr std::array<idea_filter, 6> every_idea_filter{idea_filter::active, idea_filter::open,     idea_filter::planned,
                                                              idea_filter::done,   idea_filter::declined, idea_filter::all};

/// "active", "open", …, "all": the command's choices, and what the list's
/// ◀ / ▶ buttons carry.
[[nodiscard]] auto to_string(idea_filter filter) -> std::string_view;
[[nodiscard]] auto parse_idea_filter(std::string_view text) -> std::optional<idea_filter>;
[[nodiscard]] auto shows(idea_filter filter, idea_status status) -> bool;

/// Something somebody suggested for the bot, with `/idea`.
struct idea {
    std::int64_t id = 0;
    dpp::snowflake guild_id;

    /// Who suggested it, and their name then: the id for a mention, the name
    /// for an export read outside Discord, and for somebody who has since
    /// left.
    dpp::snowflake author_id;
    std::string author_name;

    std::string text;
    idea_status status = idea_status::open;

    /// The admins' own words on it: why it was declined, what planned means.
    /// Empty for none.
    std::string note;

    std::chrono::sys_seconds created_at{};
    /// When its status, note or text last changed; its creation until then.
    std::chrono::sys_seconds updated_at{};
};

/// How many ideas a server has in each status, in `every_idea_status` order.
using idea_counts = std::array<std::size_t, every_idea_status.size()>;

/// Ideas, in SQLite.
class idea_store {
public:
    explicit idea_store(db::database& db) : db_(&db) {}

    /// The new idea's id. `id` and `updated_at` are ignored: it is numbered
    /// here, and has not changed since it was made.
    auto add(const idea& suggested) -> std::int64_t;

    [[nodiscard]] auto find(std::int64_t id, dpp::snowflake guild_id) const -> std::optional<idea>;

    /// Those `filter` shows, oldest first, which is the order they were had in.
    [[nodiscard]] auto list(dpp::snowflake guild_id, idea_filter filter) const -> std::vector<idea>;

    [[nodiscard]] auto counts(dpp::snowflake guild_id) const -> idea_counts;

    /// Writes back an idea's status, note and text. False when it does not
    /// exist, or belongs to another guild.
    auto update(const idea& changed, std::chrono::sys_seconds now) -> bool;

    auto remove(std::int64_t id, dpp::snowflake guild_id) -> bool;

private:
    db::database* db_;
};

} // namespace latibot::events
