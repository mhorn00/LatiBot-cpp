#pragma once

#include "core/db/migrations.hpp"

#include <dpp/snowflake.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace latibot::db {
class database;
} // namespace latibot::db

namespace latibot::imagegen {

/// Its tables (src/modules/imagegen/docs/Image_Generation.md §6).
[[nodiscard]] auto imagegen_steps() -> std::span<const db::migration>;

/// One image somebody asked for with /imagine, as the bot keeps it.
struct image_job {
    std::int64_t id = 0;
    /// The laptop's; empty until it took the job.
    std::string job_id{};
    dpp::snowflake guild_id{};
    dpp::snowflake channel_id{};
    dpp::snowflake user_id{};
    std::string model{};
    std::string shape{};
    /// As they wrote it: all Discord is ever shown.
    std::string prompt{};
    std::string final_prompt{};
    std::string loras{};
    std::string seed{};
    std::string image_id{};
    /// The laptop's state, or `submitting` before it took the job.
    std::string state{};
    std::string error{};
    /// Whether it counts against their caps.
    bool counts = true;
    /// The /imagine reply its progress shows on, and that a late image or a
    /// released one answers.
    dpp::snowflake reply_message_id{};
    std::chrono::sys_seconds created_at{};
    std::chrono::sys_seconds updated_at{};
    /// "sfw", or "nsfw" when it was asked for so (§2.4).
    std::string mode = "sfw";
};

/// Whether a job was asked for in NSFW mode.
[[nodiscard]] inline auto is_nsfw(const image_job& job) -> bool {
    return job.mode == "nsfw";
}

/// The state of a job the laptop hasn't taken yet.
inline constexpr std::string_view submitting = "submitting";

/// How many images a person may ask for, by window; nothing for no limit.
struct caps {
    std::optional<int> per_minute{};
    std::optional<int> per_hour{};
    std::optional<int> per_day{};
    /// Being made at once.
    std::optional<int> at_once{};

    auto operator==(const caps&) const -> bool = default;
};

/// What a server, or one of its people, has set: each window either
/// unset, which leaves it to the level above, or a limit, 0 for none.
struct cap_settings {
    std::optional<int> per_minute{};
    std::optional<int> per_hour{};
    std::optional<int> per_day{};
    std::optional<int> at_once{};

    auto operator==(const cap_settings&) const -> bool = default;
};

/// The limits until a server sets its own: ten an hour, two at once.
inline constexpr cap_settings default_caps{.per_minute = 0, .per_hour = 10, .per_day = 0, .at_once = 2};

/// `person`'s over `server`'s over `default_caps`, with 0 read as no limit.
[[nodiscard]] auto effective_caps(const cap_settings& server, const cap_settings& person) -> caps;

/// Why someone may not ask for another image now.
struct over_cap {
    /// "minute", "hour", "day" or "at once".
    std::string window{};
    int limit = 0;
    /// When the oldest image in the window leaves it; nothing for "at once".
    std::optional<std::chrono::sys_seconds> free_at{};
};

/// A job made: its row's id.
struct reserved {
    std::int64_t id = 0;
};

class job_store {
public:
    explicit job_store(db::database& db) : db_(&db) {}

    /// Writes the job down, if `limits` allow `job.user_id` another now:
    /// checked and written under one lock, so two at once can't both slip
    /// under a cap.
    auto reserve(const image_job& job, const caps& limits, std::chrono::sys_seconds now) -> std::variant<reserved, over_cap>;

    /// The laptop took it.
    auto taken(std::int64_t id, std::string_view job_id, std::chrono::sys_seconds now) -> void;

    /// The laptop refused it before it began: it never was.
    auto forget(std::int64_t id) -> void;

    auto set_reply(std::int64_t id, dpp::snowflake message_id) -> void;

    /// The model, once the laptop said which is first.
    auto set_model(std::int64_t id, std::string_view model) -> void;

    /// What the laptop now says of it.
    auto update(const image_job& job, std::chrono::sys_seconds now) -> void;

    [[nodiscard]] auto find(std::int64_t id) const -> std::optional<image_job>;
    [[nodiscard]] auto find_job(std::string_view job_id) const -> std::optional<image_job>;

    /// Jobs the laptop has, still being made or submitted: what to follow
    /// again after a restart.
    [[nodiscard]] auto pending() const -> std::vector<image_job>;

    /// Held jobs newer than `since`, which the owner may yet release.
    [[nodiscard]] auto held(std::chrono::sys_seconds since) const -> std::vector<image_job>;

    /// A server's finished images, newest first, or one person's; NSFW ones
    /// only with `with_nsfw`.
    [[nodiscard]] auto gallery(dpp::snowflake guild_id, std::optional<dpp::snowflake> user_id, bool with_nsfw = false) const
        -> std::vector<image_job>;

    /// How many images `user` has had counted in `window` before `now`.
    [[nodiscard]] auto counted_since(dpp::snowflake guild_id, dpp::snowflake user_id, std::chrono::sys_seconds since) const -> int;

    // The admins' DMs about a held image, so one admin's answer shows on
    // the others'.

    auto add_note(std::int64_t id, dpp::snowflake channel_id, dpp::snowflake message_id) -> void;
    [[nodiscard]] auto notes(std::int64_t id) const -> std::vector<std::pair<dpp::snowflake, dpp::snowflake>>;

private:
    db::database* db_;
};

/// Who in a server may ask for NSFW images (§2.4): nobody, everybody, or
/// only the people allowed one by one. A person denied never may.
enum class nsfw_policy : std::uint8_t { off, everyone, listed };

[[nodiscard]] auto to_string(nsfw_policy policy) -> std::string_view;
[[nodiscard]] auto parse_nsfw_policy(std::string_view text) -> std::optional<nsfw_policy>;

/// Whether `policy` and a person's own override, allowed or denied or
/// neither, let them ask for NSFW images.
[[nodiscard]] auto nsfw_allowed(nsfw_policy policy, std::optional<bool> person) -> bool;

/// The people a server allowed or denied NSFW images one by one.
class nsfw_store {
public:
    explicit nsfw_store(db::database& db) : db_(&db) {}

    auto set(dpp::snowflake guild_id, dpp::snowflake user_id, bool allowed) -> void;
    /// False when they had nothing set.
    auto reset(dpp::snowflake guild_id, dpp::snowflake user_id) -> bool;
    /// Allowed, denied, or nothing set.
    [[nodiscard]] auto get(dpp::snowflake guild_id, dpp::snowflake user_id) const -> std::optional<bool>;
    [[nodiscard]] auto list(dpp::snowflake guild_id) const -> std::vector<std::pair<dpp::snowflake, bool>>;

private:
    db::database* db_;
};

/// Who may not use /imagine in a server.
class block_store {
public:
    explicit block_store(db::database& db) : db_(&db) {}

    /// False when they were already on it.
    auto add(dpp::snowflake guild_id, dpp::snowflake user_id, dpp::snowflake by, std::chrono::sys_seconds now) -> bool;
    /// False when they weren't.
    auto remove(dpp::snowflake guild_id, dpp::snowflake user_id) -> bool;
    [[nodiscard]] auto blocks(dpp::snowflake guild_id, dpp::snowflake user_id) const -> bool;
    [[nodiscard]] auto list(dpp::snowflake guild_id) const -> std::vector<dpp::snowflake>;

private:
    db::database* db_;
};

/// The caps a server set, for everyone and for each person.
class cap_store {
public:
    explicit cap_store(db::database& db) : db_(&db) {}

    /// `user_id` 0 for the server's own.
    [[nodiscard]] auto get(dpp::snowflake guild_id, dpp::snowflake user_id) const -> cap_settings;
    /// Changes only what `changed` sets.
    auto set(dpp::snowflake guild_id, dpp::snowflake user_id, const cap_settings& changed) -> void;
    /// False when there was nothing to clear.
    auto clear(dpp::snowflake guild_id, dpp::snowflake user_id) -> bool;
    /// The people with caps of their own.
    [[nodiscard]] auto people(dpp::snowflake guild_id) const -> std::vector<dpp::snowflake>;

    [[nodiscard]] auto effective(dpp::snowflake guild_id, dpp::snowflake user_id) const -> caps {
        return effective_caps(get(guild_id, dpp::snowflake{}), get(guild_id, user_id));
    }

private:
    db::database* db_;
};

} // namespace latibot::imagegen
