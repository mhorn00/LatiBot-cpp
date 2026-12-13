#include "store.hpp"

#include "core/db/database.hpp"
#include "core/db/migrations.hpp"

#include <array>
#include <format>
#include <tuple>
#include <utility>

namespace latibot::imagegen {
namespace {

// Append only: once a version has shipped, its SQL is never edited, and a
// change becomes the next version.
constexpr std::array<db::migration, 2> steps{{
    {.version = 1, .name = "images, blocks and caps", .sql = R"sql(
        -- Every image asked for with /imagine.
        CREATE TABLE imagegen_jobs (
            id               INTEGER PRIMARY KEY,
            -- The laptop's id for it; NULL until the laptop took it.
            job_id           TEXT UNIQUE,
            guild_id         INTEGER NOT NULL,
            channel_id       INTEGER NOT NULL,
            user_id          INTEGER NOT NULL,
            model            TEXT    NOT NULL,
            shape            TEXT    NOT NULL,
            -- As they wrote it, which is all Discord is shown.
            prompt           TEXT    NOT NULL,
            -- As the laptop made it, filtered and with its tags: for the
            -- log and the owner only.
            final_prompt     TEXT    NOT NULL DEFAULT '',
            -- The character LoRAs the laptop added, comma-separated.
            loras            TEXT    NOT NULL DEFAULT '',
            seed             TEXT    NOT NULL DEFAULT '',
            image_id         TEXT    NOT NULL DEFAULT '',
            -- 'submitting', then the laptop's: filtering, queued, running,
            -- done, failed, held, released or discarded.
            state            TEXT    NOT NULL,
            -- Why it failed, as the laptop said.
            error            TEXT    NOT NULL DEFAULT '',
            -- Whether it counts against their caps: failures the laptop
            -- caused, and held images, give the slot back.
            counts           INTEGER NOT NULL DEFAULT 1,
            -- The /imagine reply; 0 until it is known.
            reply_message_id INTEGER NOT NULL DEFAULT 0,
            -- Unix seconds.
            created_at       INTEGER NOT NULL,
            updated_at       INTEGER NOT NULL
        );
        CREATE INDEX imagegen_jobs_by_user ON imagegen_jobs (guild_id, user_id, created_at);
        CREATE INDEX imagegen_jobs_by_state ON imagegen_jobs (state);

        -- The admins' DMs about a held image.
        CREATE TABLE imagegen_held_notes (
            job        INTEGER NOT NULL REFERENCES imagegen_jobs (id) ON DELETE CASCADE,
            channel_id INTEGER NOT NULL,
            message_id INTEGER NOT NULL,
            PRIMARY KEY (job, message_id)
        );

        -- Who may not use /imagine in a server.
        CREATE TABLE imagegen_blocked (
            guild_id INTEGER NOT NULL,
            user_id  INTEGER NOT NULL,
            added_by INTEGER NOT NULL,
            added_at INTEGER NOT NULL,
            PRIMARY KEY (guild_id, user_id)
        );

        -- A server's caps (user_id 0) and its people's. NULL leaves a
        -- window to the level above; 0 is no limit.
        CREATE TABLE imagegen_caps (
            guild_id   INTEGER NOT NULL,
            user_id    INTEGER NOT NULL,
            per_minute INTEGER,
            per_hour   INTEGER,
            per_day    INTEGER,
            at_once    INTEGER,
            PRIMARY KEY (guild_id, user_id)
        );
     )sql"},
    {.version = 2, .name = "nsfw mode", .sql = R"sql(
        -- 'sfw', or 'nsfw' for an image asked for in NSFW mode.
        ALTER TABLE imagegen_jobs ADD COLUMN mode TEXT NOT NULL DEFAULT 'sfw';

        -- The people a server allowed (1) or denied (0) NSFW images one
        -- by one. A denial wins over the server's setting.
        CREATE TABLE imagegen_nsfw_users (
            guild_id INTEGER NOT NULL,
            user_id  INTEGER NOT NULL,
            allowed  INTEGER NOT NULL,
            PRIMARY KEY (guild_id, user_id)
        );
     )sql"},
}};

constexpr std::string_view job_columns =
    "id, job_id, guild_id, channel_id, user_id, model, shape, prompt, final_prompt, loras, seed, image_id, state, error, counts, "
    "reply_message_id, created_at, updated_at, mode";

auto read_job(const db::statement& row) -> image_job {
    image_job job;
    job.id = row.get<std::int64_t>(0);
    job.job_id = row.get<std::optional<std::string>>(1).value_or("");
    job.guild_id = row.get<dpp::snowflake>(2);
    job.channel_id = row.get<dpp::snowflake>(3);
    job.user_id = row.get<dpp::snowflake>(4);
    job.model = row.get<std::string>(5);
    job.shape = row.get<std::string>(6);
    job.prompt = row.get<std::string>(7);
    job.final_prompt = row.get<std::string>(8);
    job.loras = row.get<std::string>(9);
    job.seed = row.get<std::string>(10);
    job.image_id = row.get<std::string>(11);
    job.state = row.get<std::string>(12);
    job.error = row.get<std::string>(13);
    job.counts = row.get<bool>(14);
    job.reply_message_id = row.get<dpp::snowflake>(15);
    job.created_at = row.get<std::chrono::sys_seconds>(16);
    job.updated_at = row.get<std::chrono::sys_seconds>(17);
    job.mode = row.get<std::string>(18);
    return job;
}

auto read_jobs(db::statement& query) -> std::vector<image_job> {
    std::vector<image_job> found;
    while (query.step())
        found.push_back(read_job(query));
    return found;
}

/// A limit as it is stored: a set one, or NULL.
auto stored(std::optional<int> limit) -> std::optional<std::int64_t> {
    return limit ? std::optional<std::int64_t>(*limit) : std::nullopt;
}

/// The person's, else the server's, else the default; 0 is no limit.
auto pick(std::optional<int> person, std::optional<int> server, std::optional<int> fallback) -> std::optional<int> {
    const int chosen = person.value_or(server.value_or(fallback.value_or(0)));
    return chosen > 0 ? std::optional<int>(chosen) : std::nullopt;
}

} // namespace

auto imagegen_steps() -> std::span<const db::migration> {
    return steps;
}

auto effective_caps(const cap_settings& server, const cap_settings& person) -> caps {
    return {.per_minute = pick(person.per_minute, server.per_minute, default_caps.per_minute),
            .per_hour = pick(person.per_hour, server.per_hour, default_caps.per_hour),
            .per_day = pick(person.per_day, server.per_day, default_caps.per_day),
            .at_once = pick(person.at_once, server.at_once, default_caps.at_once)};
}

// --------------------------------------------------------------------------

auto job_store::reserve(const image_job& job, const caps& limits, std::chrono::sys_seconds now) -> std::variant<reserved, over_cap> {
    const auto guard = db_->lock();

    if (limits.at_once) {
        auto query = db_->prepare(
            "SELECT COUNT(*) FROM imagegen_jobs WHERE guild_id = ? AND user_id = ? "
            "AND state IN ('submitting', 'filtering', 'queued', 'running', 'unknown')",
            job.guild_id, job.user_id);
        if (query.step() && query.get<int>(0) >= *limits.at_once) {
            return over_cap{.window = "at once", .limit = *limits.at_once, .free_at = std::nullopt};
        }
    }

    const std::array<std::tuple<std::string_view, std::optional<int>, std::chrono::seconds>, 3> windows{{
        {"minute", limits.per_minute, std::chrono::minutes(1)},
        {"hour", limits.per_hour, std::chrono::hours(1)},
        {"day", limits.per_day, std::chrono::days(1)},
    }};
    for (const auto& [window, limit, length] : windows) {
        if (!limit) continue;
        auto query = db_->prepare(
            "SELECT COUNT(*), MIN(created_at) FROM imagegen_jobs WHERE guild_id = ? AND user_id = ? AND counts = 1 AND created_at > ?",
            job.guild_id, job.user_id, now - length);
        if (!query.step()) continue;
        if (query.get<int>(0) >= *limit) {
            return over_cap{.window = std::string(window), .limit = *limit, .free_at = query.get<std::chrono::sys_seconds>(1) + length};
        }
    }

    db_->prepare(
           "INSERT INTO imagegen_jobs (guild_id, channel_id, user_id, model, shape, prompt, seed, state, counts, created_at, updated_at, "
           "mode) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 1, ?, ?, ?)",
           job.guild_id, job.channel_id, job.user_id, job.model, job.shape, job.prompt, job.seed, submitting, now, now, job.mode)
        .run();
    return reserved{.id = db_->last_insert_rowid()};
}

auto job_store::taken(std::int64_t id, std::string_view job_id, std::chrono::sys_seconds now) -> void {
    db_->prepare("UPDATE imagegen_jobs SET job_id = ?, state = 'filtering', updated_at = ? WHERE id = ?", job_id, now, id).run();
}

auto job_store::forget(std::int64_t id) -> void {
    db_->prepare("DELETE FROM imagegen_jobs WHERE id = ?", id).run();
}

auto job_store::set_reply(std::int64_t id, dpp::snowflake message_id) -> void {
    db_->prepare("UPDATE imagegen_jobs SET reply_message_id = ? WHERE id = ?", message_id, id).run();
}

auto job_store::set_model(std::int64_t id, std::string_view model) -> void {
    db_->prepare("UPDATE imagegen_jobs SET model = ? WHERE id = ?", model, id).run();
}

auto job_store::update(const image_job& job, std::chrono::sys_seconds now) -> void {
    db_->prepare(
           "UPDATE imagegen_jobs SET final_prompt = ?, loras = ?, seed = ?, image_id = ?, state = ?, error = ?, counts = ?, "
           "updated_at = ? WHERE id = ?",
           job.final_prompt, job.loras, job.seed, job.image_id, job.state, job.error, job.counts, now, job.id)
        .run();
}

auto job_store::find(std::int64_t id) const -> std::optional<image_job> {
    auto query = db_->prepare(std::format("SELECT {} FROM imagegen_jobs WHERE id = ?", job_columns), id);
    return query.step() ? std::optional(read_job(query)) : std::nullopt;
}

auto job_store::find_job(std::string_view job_id) const -> std::optional<image_job> {
    auto query = db_->prepare(std::format("SELECT {} FROM imagegen_jobs WHERE job_id = ?", job_columns), job_id);
    return query.step() ? std::optional(read_job(query)) : std::nullopt;
}

auto job_store::pending() const -> std::vector<image_job> {
    auto query =
        db_->prepare(std::format("SELECT {} FROM imagegen_jobs WHERE state IN ('submitting', 'filtering', 'queued', "
                                 "'running', 'unknown') ORDER BY id",
                                 job_columns));
    return read_jobs(query);
}

auto job_store::held(std::chrono::sys_seconds since) const -> std::vector<image_job> {
    auto query =
        db_->prepare(std::format("SELECT {} FROM imagegen_jobs WHERE state = 'held' AND created_at > ? ORDER BY id", job_columns), since);
    return read_jobs(query);
}

auto job_store::gallery(dpp::snowflake guild_id, std::optional<dpp::snowflake> user_id, bool with_nsfw) const -> std::vector<image_job> {
    auto query = db_->prepare(std::format("SELECT {} FROM imagegen_jobs WHERE guild_id = ? AND state IN ('done', 'released') "
                                          "AND (? OR mode != 'nsfw') AND (? = 0 OR user_id = ?) ORDER BY id DESC",
                                          job_columns),
                              guild_id, with_nsfw, user_id.has_value(), user_id.value_or(dpp::snowflake{}));
    return read_jobs(query);
}

auto job_store::counted_since(dpp::snowflake guild_id, dpp::snowflake user_id, std::chrono::sys_seconds since) const -> int {
    auto query = db_->prepare("SELECT COUNT(*) FROM imagegen_jobs WHERE guild_id = ? AND user_id = ? AND counts = 1 AND created_at > ?",
                              guild_id, user_id, since);
    return query.step() ? query.get<int>(0) : 0;
}

auto job_store::add_note(std::int64_t id, dpp::snowflake channel_id, dpp::snowflake message_id) -> void {
    db_->prepare("INSERT OR IGNORE INTO imagegen_held_notes (job, channel_id, message_id) VALUES (?, ?, ?)", id, channel_id, message_id)
        .run();
}

auto job_store::notes(std::int64_t id) const -> std::vector<std::pair<dpp::snowflake, dpp::snowflake>> {
    auto query = db_->prepare("SELECT channel_id, message_id FROM imagegen_held_notes WHERE job = ?", id);
    std::vector<std::pair<dpp::snowflake, dpp::snowflake>> found;
    while (query.step())
        found.emplace_back(query.get<dpp::snowflake>(0), query.get<dpp::snowflake>(1));
    return found;
}

// --------------------------------------------------------------------------

auto to_string(nsfw_policy policy) -> std::string_view {
    switch (policy) {
    case nsfw_policy::off:
        return "off";
    case nsfw_policy::everyone:
        return "everyone";
    case nsfw_policy::listed:
        return "listed";
    }
    return "off";
}

auto parse_nsfw_policy(std::string_view text) -> std::optional<nsfw_policy> {
    for (const nsfw_policy policy : {nsfw_policy::off, nsfw_policy::everyone, nsfw_policy::listed}) {
        if (text == to_string(policy)) return policy;
    }
    return std::nullopt;
}

auto nsfw_allowed(nsfw_policy policy, std::optional<bool> person) -> bool {
    if (person == false) return false; // A denial always wins.
    switch (policy) {
    case nsfw_policy::off:
        return false;
    case nsfw_policy::everyone:
        return true;
    case nsfw_policy::listed:
        return person == true;
    }
    return false;
}

auto nsfw_store::set(dpp::snowflake guild_id, dpp::snowflake user_id, bool allowed) -> void {
    db_->prepare(
           "INSERT INTO imagegen_nsfw_users (guild_id, user_id, allowed) VALUES (?, ?, ?) "
           "ON CONFLICT (guild_id, user_id) DO UPDATE SET allowed = excluded.allowed",
           guild_id, user_id, allowed)
        .run();
}

auto nsfw_store::reset(dpp::snowflake guild_id, dpp::snowflake user_id) -> bool {
    const auto guard = db_->lock();
    db_->prepare("DELETE FROM imagegen_nsfw_users WHERE guild_id = ? AND user_id = ?", guild_id, user_id).run();
    return db_->changes() > 0;
}

auto nsfw_store::get(dpp::snowflake guild_id, dpp::snowflake user_id) const -> std::optional<bool> {
    auto query = db_->prepare("SELECT allowed FROM imagegen_nsfw_users WHERE guild_id = ? AND user_id = ?", guild_id, user_id);
    if (!query.step()) return std::nullopt;
    return query.get<bool>(0);
}

auto nsfw_store::list(dpp::snowflake guild_id) const -> std::vector<std::pair<dpp::snowflake, bool>> {
    auto query =
        db_->prepare("SELECT user_id, allowed FROM imagegen_nsfw_users WHERE guild_id = ? ORDER BY allowed DESC, user_id", guild_id);
    std::vector<std::pair<dpp::snowflake, bool>> found;
    while (query.step())
        found.emplace_back(query.get<dpp::snowflake>(0), query.get<bool>(1));
    return found;
}

// --------------------------------------------------------------------------

auto block_store::add(dpp::snowflake guild_id, dpp::snowflake user_id, dpp::snowflake by, std::chrono::sys_seconds now) -> bool {
    const auto guard = db_->lock();
    db_->prepare("INSERT OR IGNORE INTO imagegen_blocked (guild_id, user_id, added_by, added_at) VALUES (?, ?, ?, ?)", guild_id, user_id,
                 by, now)
        .run();
    return db_->changes() > 0;
}

auto block_store::remove(dpp::snowflake guild_id, dpp::snowflake user_id) -> bool {
    const auto guard = db_->lock();
    db_->prepare("DELETE FROM imagegen_blocked WHERE guild_id = ? AND user_id = ?", guild_id, user_id).run();
    return db_->changes() > 0;
}

auto block_store::blocks(dpp::snowflake guild_id, dpp::snowflake user_id) const -> bool {
    auto query = db_->prepare("SELECT 1 FROM imagegen_blocked WHERE guild_id = ? AND user_id = ?", guild_id, user_id);
    return query.step();
}

auto block_store::list(dpp::snowflake guild_id) const -> std::vector<dpp::snowflake> {
    auto query = db_->prepare("SELECT user_id FROM imagegen_blocked WHERE guild_id = ? ORDER BY added_at", guild_id);
    std::vector<dpp::snowflake> found;
    while (query.step())
        found.push_back(query.get<dpp::snowflake>(0));
    return found;
}

// --------------------------------------------------------------------------

auto cap_store::get(dpp::snowflake guild_id, dpp::snowflake user_id) const -> cap_settings {
    auto query = db_->prepare("SELECT per_minute, per_hour, per_day, at_once FROM imagegen_caps WHERE guild_id = ? AND user_id = ?",
                              guild_id, user_id);
    if (!query.step()) return {};
    return {.per_minute = query.get<std::optional<int>>(0),
            .per_hour = query.get<std::optional<int>>(1),
            .per_day = query.get<std::optional<int>>(2),
            .at_once = query.get<std::optional<int>>(3)};
}

auto cap_store::set(dpp::snowflake guild_id, dpp::snowflake user_id, const cap_settings& changed) -> void {
    const auto guard = db_->lock();
    cap_settings merged = get(guild_id, user_id);
    if (changed.per_minute) merged.per_minute = changed.per_minute;
    if (changed.per_hour) merged.per_hour = changed.per_hour;
    if (changed.per_day) merged.per_day = changed.per_day;
    if (changed.at_once) merged.at_once = changed.at_once;
    db_->prepare(
           "INSERT INTO imagegen_caps (guild_id, user_id, per_minute, per_hour, per_day, at_once) VALUES (?, ?, ?, ?, ?, ?) "
           "ON CONFLICT (guild_id, user_id) DO UPDATE SET per_minute = excluded.per_minute, per_hour = excluded.per_hour, "
           "per_day = excluded.per_day, at_once = excluded.at_once",
           guild_id, user_id, stored(merged.per_minute), stored(merged.per_hour), stored(merged.per_day), stored(merged.at_once))
        .run();
}

auto cap_store::clear(dpp::snowflake guild_id, dpp::snowflake user_id) -> bool {
    const auto guard = db_->lock();
    db_->prepare("DELETE FROM imagegen_caps WHERE guild_id = ? AND user_id = ?", guild_id, user_id).run();
    return db_->changes() > 0;
}

auto cap_store::people(dpp::snowflake guild_id) const -> std::vector<dpp::snowflake> {
    auto query = db_->prepare("SELECT user_id FROM imagegen_caps WHERE guild_id = ? AND user_id != 0 ORDER BY user_id", guild_id);
    std::vector<dpp::snowflake> found;
    while (query.step())
        found.push_back(query.get<dpp::snowflake>(0));
    return found;
}

} // namespace latibot::imagegen
