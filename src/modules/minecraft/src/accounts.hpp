#pragma once

#include "core/db/migrations.hpp"

#include <dpp/snowflake.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::db {
class database;
}

namespace latibot::minecraft {

/// The module's tables, version 1 first (docs/modules/Module_Plan_Final.md §7.1).
[[nodiscard]] auto minecraft_schema() noexcept -> std::span<const db::migration>;

/// A Minecraft account linked to a Discord user, who may have several
/// (src/modules/minecraft/docs/Minecraft.md §3.3).
struct linked_account {
    dpp::snowflake user_id;
    /// Hyphenated, lower case.
    std::string uuid;
    /// Its name when it was linked, or when it was last seen joining.
    std::string name;
    std::chrono::sys_seconds linked_at{};
    /// Who linked it: the user, or an admin for them.
    dpp::snowflake linked_by;
};

/// Linked accounts, in the `minecraft_accounts` table. An account belongs to
/// one Discord user at most.
class account_store {
public:
    explicit account_store(db::database& db) : db_(&db) {}

    /// Links it, unless another user has it: then nothing changes, and that
    /// user is returned. Linking one already yours renames it.
    auto link(const linked_account& account) -> std::optional<dpp::snowflake>;

    /// Unlinks the account called `name`, or with that UUID; with
    /// `owner`, only if it is theirs. What was unlinked, if anything.
    auto unlink(std::string_view name_or_uuid, std::optional<dpp::snowflake> owner) -> std::optional<linked_account>;

    [[nodiscard]] auto find(std::string_view name_or_uuid) const -> std::optional<linked_account>;
    [[nodiscard]] auto of(dpp::snowflake user_id) const -> std::vector<linked_account>;
    /// Every link, by user, then name.
    [[nodiscard]] auto all() const -> std::vector<linked_account>;

    /// Records the name an account joined with, after a rename.
    auto rename(std::string_view uuid, std::string_view name) -> void;

private:
    db::database* db_;
};

/// Who asked to be told when someone joins, in the `minecraft_watches`
/// table. An empty player means anyone.
class watch_store {
public:
    explicit watch_store(db::database& db) : db_(&db) {}

    /// True when it is new.
    auto add(dpp::snowflake user_id, std::string_view player) -> bool;
    /// True when there was one to remove.
    auto remove(dpp::snowflake user_id, std::string_view player) -> bool;
    /// Whom they watch for, by name; empty for anyone.
    [[nodiscard]] auto of(dpp::snowflake user_id) const -> std::vector<std::string>;
    /// Who wants to know that `player` joined: those watching for them, and
    /// those watching for anyone.
    [[nodiscard]] auto watchers(std::string_view player) const -> std::vector<dpp::snowflake>;

private:
    db::database* db_;
};

} // namespace latibot::minecraft
