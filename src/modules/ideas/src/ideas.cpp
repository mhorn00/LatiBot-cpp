#include "ideas.hpp"

#include "core/db/database.hpp"
#include "core/db/statement.hpp"
#include "core/util/text.hpp"

#include <algorithm>
#include <format>

namespace latibot::events {
namespace {

/// Every column of an idea, in the order `read_row` expects.
constexpr std::string_view row_columns = "id, guild_id, author_id, author_name, text, status, note, created_at, updated_at";

auto read_row(const db::statement& row) -> idea {
    idea found;
    found.id = row.get<std::int64_t>(0);
    found.guild_id = row.get<dpp::snowflake>(1);
    found.author_id = row.get<dpp::snowflake>(2);
    found.author_name = row.get<std::string>(3);
    found.text = row.get<std::string>(4);
    // A status this build does not know, written by a newer one, reads as
    // open rather than hiding the idea.
    found.status = parse_idea_status(row.get<std::string>(5)).value_or(idea_status::open);
    found.note = row.get<std::string>(6);
    found.created_at = row.get<std::chrono::sys_seconds>(7);
    found.updated_at = row.get<std::chrono::sys_seconds>(8);
    return found;
}

} // namespace

auto to_string(idea_status status) -> std::string_view {
    switch (status) {
    case idea_status::open:
        return "open";
    case idea_status::planned:
        return "planned";
    case idea_status::done:
        return "done";
    case idea_status::declined:
        return "declined";
    }
    return "open";
}

auto parse_idea_status(std::string_view text) -> std::optional<idea_status> {
    const std::string_view wanted = util::trim(text);
    for (const idea_status status : every_idea_status) {
        if (util::equals_ignoring_case(wanted, to_string(status))) return status;
    }
    return std::nullopt;
}

auto to_string(idea_filter filter) -> std::string_view {
    switch (filter) {
    case idea_filter::active:
        return "active";
    case idea_filter::open:
        return "open";
    case idea_filter::planned:
        return "planned";
    case idea_filter::done:
        return "done";
    case idea_filter::declined:
        return "declined";
    case idea_filter::all:
        return "all";
    }
    return "active";
}

auto parse_idea_filter(std::string_view text) -> std::optional<idea_filter> {
    const std::string_view wanted = util::trim(text);
    for (const idea_filter filter : every_idea_filter) {
        if (util::equals_ignoring_case(wanted, to_string(filter))) return filter;
    }
    return std::nullopt;
}

auto shows(idea_filter filter, idea_status status) -> bool {
    switch (filter) {
    case idea_filter::active:
        return status == idea_status::open || status == idea_status::planned;
    case idea_filter::open:
        return status == idea_status::open;
    case idea_filter::planned:
        return status == idea_status::planned;
    case idea_filter::done:
        return status == idea_status::done;
    case idea_filter::declined:
        return status == idea_status::declined;
    case idea_filter::all:
        return true;
    }
    return true;
}

// --------------------------------------------------------------------------

auto idea_store::add(const idea& suggested) -> std::int64_t {
    const auto guard = db_->lock();

    db_->prepare(
           "INSERT INTO ideas (guild_id, author_id, author_name, text, status, note, created_at, updated_at) "
           "VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
           suggested.guild_id, suggested.author_id, suggested.author_name, suggested.text, to_string(suggested.status), suggested.note,
           suggested.created_at, suggested.created_at)
        .run();

    return db_->last_insert_rowid();
}

auto idea_store::find(std::int64_t id, dpp::snowflake guild_id) const -> std::optional<idea> {
    const auto guard = db_->lock();

    auto query = db_->prepare(std::format("SELECT {} FROM ideas WHERE id = ? AND guild_id = ?", row_columns), id, guild_id);
    return query.step() ? std::optional(read_row(query)) : std::nullopt;
}

auto idea_store::list(dpp::snowflake guild_id, idea_filter filter) const -> std::vector<idea> {
    const auto guard = db_->lock();

    // Filtered here rather than in SQL: a server's ideas are a few hundred
    // at most, and one rule for what a filter shows beats two.
    auto query = db_->prepare(std::format("SELECT {} FROM ideas WHERE guild_id = ? ORDER BY id", row_columns), guild_id);

    std::vector<idea> found;
    while (query.step()) {
        idea each = read_row(query);
        if (shows(filter, each.status)) found.push_back(std::move(each));
    }
    return found;
}

auto idea_store::counts(dpp::snowflake guild_id) const -> idea_counts {
    const auto guard = db_->lock();

    auto query = db_->prepare("SELECT status, COUNT(*) FROM ideas WHERE guild_id = ? GROUP BY status", guild_id);

    idea_counts counted{};
    while (query.step()) {
        const idea_status status = parse_idea_status(query.get<std::string>(0)).value_or(idea_status::open);
        const auto at = static_cast<std::size_t>(std::ranges::find(every_idea_status, status) - every_idea_status.begin());
        counted.at(at) += query.get<std::size_t>(1);
    }
    return counted;
}

auto idea_store::update(const idea& changed, std::chrono::sys_seconds now) -> bool {
    const auto guard = db_->lock();

    db_->prepare("UPDATE ideas SET text = ?, status = ?, note = ?, updated_at = ? WHERE id = ? AND guild_id = ?", changed.text,
                 to_string(changed.status), changed.note, now, changed.id, changed.guild_id)
        .run();
    return db_->changes() > 0;
}

auto idea_store::remove(std::int64_t id, dpp::snowflake guild_id) -> bool {
    const auto guard = db_->lock();

    db_->prepare("DELETE FROM ideas WHERE id = ? AND guild_id = ?", id, guild_id).run();
    return db_->changes() > 0;
}

} // namespace latibot::events
