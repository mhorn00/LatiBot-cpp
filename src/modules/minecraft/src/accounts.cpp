#include "accounts.hpp"

#include "core/db/database.hpp"
#include "core/util/text.hpp"

#include <array>
#include <format>

namespace latibot::minecraft {
namespace {

// Append only: once a version has shipped, its SQL is never edited, and a
// change becomes the next version.
constexpr std::array<db::migration, 1> steps{{
    {.version = 1, .name = "accounts and watches", .sql = R"sql(
        -- Minecraft accounts linked to Discord users, who are allowlisted
        -- on the server for them. One user may have several accounts; an
        -- account has one user.
        CREATE TABLE minecraft_accounts (
            uuid      TEXT    PRIMARY KEY,
            user_id   INTEGER NOT NULL,

            -- Its name when linked, or when last seen joining.
            name      TEXT    NOT NULL,

            -- Unix seconds, and who linked it: the user, or an admin.
            linked_at INTEGER NOT NULL,
            linked_by INTEGER NOT NULL
        );

        CREATE INDEX minecraft_accounts_by_user ON minecraft_accounts (user_id);

        -- Who is told, in a DM, when a player joins. An empty player is
        -- anyone.
        CREATE TABLE minecraft_watches (
            user_id    INTEGER NOT NULL,
            -- Lower case.
            player     TEXT    NOT NULL,
            created_at INTEGER NOT NULL DEFAULT (unixepoch()),
            PRIMARY KEY (user_id, player)
        );
     )sql"},
}};

constexpr std::string_view account_columns = "uuid, user_id, name, linked_at, linked_by";

auto read_account(const db::statement& row) -> linked_account {
    return {.user_id = dpp::snowflake(row.get<std::uint64_t>(1)),
            .uuid = row.get<std::string>(0),
            .name = row.get<std::string>(2),
            .linked_at = std::chrono::sys_seconds(std::chrono::seconds(row.get<std::int64_t>(3))),
            .linked_by = dpp::snowflake(row.get<std::uint64_t>(4))};
}

} // namespace

auto minecraft_schema() noexcept -> std::span<const db::migration> {
    return steps;
}

auto account_store::link(const linked_account& account) -> std::optional<dpp::snowflake> {
    const auto guard = db_->lock();
    if (const auto existing = find(account.uuid); existing && existing->user_id != account.user_id) return existing->user_id;
    db_->prepare(
           "INSERT INTO minecraft_accounts (uuid, user_id, name, linked_at, linked_by) VALUES (?, ?, ?, ?, ?) "
           "ON CONFLICT (uuid) DO UPDATE SET name = excluded.name",
           account.uuid, account.user_id, account.name, account.linked_at.time_since_epoch().count(), account.linked_by)
        .run();
    return std::nullopt;
}

auto account_store::unlink(std::string_view name_or_uuid, std::optional<dpp::snowflake> owner) -> std::optional<linked_account> {
    const auto guard = db_->lock();
    auto found = find(name_or_uuid);
    if (!found || (owner && found->user_id != *owner)) return std::nullopt;
    db_->prepare("DELETE FROM minecraft_accounts WHERE uuid = ?", found->uuid).run();
    return found;
}

auto account_store::find(std::string_view name_or_uuid) const -> std::optional<linked_account> {
    const auto guard = db_->lock();
    const std::string wanted = util::to_lower(name_or_uuid);
    auto query = db_->prepare(std::format("SELECT {} FROM minecraft_accounts WHERE uuid = ? OR lower(name) = ? LIMIT 1", account_columns),
                              wanted, wanted);
    return query.step() ? std::optional(read_account(query)) : std::nullopt;
}

auto account_store::of(dpp::snowflake user_id) const -> std::vector<linked_account> {
    const auto guard = db_->lock();
    auto query =
        db_->prepare(std::format("SELECT {} FROM minecraft_accounts WHERE user_id = ? ORDER BY lower(name)", account_columns), user_id);
    std::vector<linked_account> found;
    while (query.step()) {
        found.push_back(read_account(query));
    }
    return found;
}

auto account_store::all() const -> std::vector<linked_account> {
    const auto guard = db_->lock();
    auto query = db_->prepare(std::format("SELECT {} FROM minecraft_accounts ORDER BY user_id, lower(name)", account_columns));
    std::vector<linked_account> found;
    while (query.step()) {
        found.push_back(read_account(query));
    }
    return found;
}

auto account_store::rename(std::string_view uuid, std::string_view name) -> void {
    const auto guard = db_->lock();
    db_->prepare("UPDATE minecraft_accounts SET name = ? WHERE uuid = ? AND name <> ?", name, util::to_lower(uuid), name).run();
}

auto watch_store::add(dpp::snowflake user_id, std::string_view player) -> bool {
    const auto guard = db_->lock();
    db_->prepare("INSERT OR IGNORE INTO minecraft_watches (user_id, player) VALUES (?, ?)", user_id, util::to_lower(player)).run();
    return db_->changes() > 0;
}

auto watch_store::remove(dpp::snowflake user_id, std::string_view player) -> bool {
    const auto guard = db_->lock();
    db_->prepare("DELETE FROM minecraft_watches WHERE user_id = ? AND player = ?", user_id, util::to_lower(player)).run();
    return db_->changes() > 0;
}

auto watch_store::of(dpp::snowflake user_id) const -> std::vector<std::string> {
    const auto guard = db_->lock();
    auto query = db_->prepare("SELECT player FROM minecraft_watches WHERE user_id = ? ORDER BY player", user_id);
    std::vector<std::string> found;
    while (query.step()) {
        found.push_back(query.get<std::string>(0));
    }
    return found;
}

auto watch_store::watchers(std::string_view player) const -> std::vector<dpp::snowflake> {
    const auto guard = db_->lock();
    auto query = db_->prepare("SELECT DISTINCT user_id FROM minecraft_watches WHERE player = ? OR player = '' ORDER BY user_id",
                              util::to_lower(player));
    std::vector<dpp::snowflake> found;
    while (query.step()) {
        found.emplace_back(query.get<std::uint64_t>(0));
    }
    return found;
}

} // namespace latibot::minecraft
