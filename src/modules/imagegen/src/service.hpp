#pragma once

#include "api.hpp"
#include "gpu.hpp"
#include "imagegen_config.hpp"
#include "store.hpp"

#include "core/ports/result.hpp"
#include "core/util/blocking_worker.hpp"

#include <dpp/coro/task.h>
#include <dpp/message.h>
#include <dpp/snowflake.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::ports {
class clock;
class discord_gateway;
} // namespace latibot::ports

namespace latibot::imagegen {

/// The /imagine reply a job's progress shows on, while Discord lets the bot
/// edit it: an interaction's token lasts 15 minutes.
struct live_reply {
    dpp::snowflake application_id{};
    std::string token{};
    /// When to stop editing it, a little before the token runs out.
    std::chrono::steady_clock::time_point until{};
};

/// What came of sending a job to the laptop.
struct submit_outcome {
    /// The laptop took it, and it is being followed.
    bool taken = false;
    /// What the reply should say: the progress, or why not.
    dpp::message reply{};
    /// The laptop was off: a reply that may offer to ask an admin.
    bool offline = false;
};

/// Everything an image goes through, from /imagine to the channel
/// (src/modules/imagegen/docs/Image_Generation.md §3).
///
/// Discord is reached through the gateway and `direct_message`, the laptop
/// through `laptop_api`, and time through the clock and `sleep`, so a test
/// drives all of it.
class image_service {
public:
    image_service(const imagegen_config& config, laptop_api& api, job_store& jobs, ports::discord_gateway& gateway, ports::clock& clock);

    /// Waits; the module's uses the cluster's timer.
    std::function<dpp::task<void>(std::chrono::seconds)> sleep;

    /// Sends a DM; nothing set sends none.
    std::function<dpp::task<ports::result<dpp::message>>(dpp::snowflake user, dpp::message message)> direct_message;

    /// Who is told of held images and asked to turn image gen on: config.json's
    /// trusted_users.
    std::vector<dpp::snowflake> admins;

    [[nodiscard]] auto api() -> laptop_api& { return *api_; }
    [[nodiscard]] auto config() const -> const imagegen_config& { return *config_; }

    // ----------------------------------------------------------------------
    // Models
    // ----------------------------------------------------------------------

    /// The models the laptop last listed; empty before it has.
    [[nodiscard]] auto models() const -> std::vector<model_info>;

    /// Whether the list is old enough to ask for again.
    [[nodiscard]] auto models_stale() const -> bool;

    /// Asks the laptop for the list, and keeps it.
    auto refresh_models() -> dpp::task<api_result<std::vector<model_info>>>;

    /// Asks for it in the background when it is stale, at most once at a time.
    auto refresh_models_soon(const std::function<void(dpp::task<void>)>& detach) -> void;

    // ----------------------------------------------------------------------
    // Jobs
    // ----------------------------------------------------------------------

    /// Sends a reserved job to the laptop. A refusal forgets it, except a
    /// blocked prompt, which counts.
    auto submit(std::int64_t row, std::string user_name) -> dpp::task<submit_outcome>;

    /// Follows a job until it is done, failed or held, showing its progress
    /// on `reply` while it may, and its end there or, once it may not, in
    /// the channel.
    auto follow(std::int64_t row, std::optional<live_reply> reply) -> dpp::task<void>;

    /// Follows again whatever was being made when the bot stopped, which
    /// ends in the channel.
    auto resume(const std::function<void(dpp::task<void>, std::string)>& detach) -> void;

    /// Asks after every held image the owner may yet release from the
    /// laptop's gallery, for seven days.
    auto check_held() -> dpp::task<void>;

    /// Asks the laptop to cancel a job: what to tell whoever pressed Cancel.
    auto cancel(std::int64_t row, dpp::snowflake by, bool may_manage) -> dpp::task<std::string>;

    /// An admin's answer to a held image: what to tell them.
    auto release(std::int64_t row, dpp::snowflake by) -> dpp::task<std::string>;
    auto discard(std::int64_t row, dpp::snowflake by) -> dpp::task<std::string>;

    [[nodiscard]] auto is_admin(dpp::snowflake user) const -> bool;

    // ----------------------------------------------------------------------
    // The GPU
    // ----------------------------------------------------------------------

    [[nodiscard]] auto has_gpu_switch() const -> bool { return !gpu_words_.empty(); }

    /// Runs the switch with `action`: `status`, `on <hours>` or `off`.
    auto gpu(std::string action) -> dpp::task<gpu_outcome>;

    /// Whether `user` may ask the admins now: once each half hour, and once a
    /// half hour in each server. Takes the turn when they may.
    auto may_ask(dpp::snowflake guild, dpp::snowflake user) -> bool;

    /// What `run` stands in for in tests.
    std::function<util::run_result(const util::program&)> run_program;

private:
    /// Where a finished image goes, and how it gets there.
    auto deliver(image_job job, job_status status, std::optional<live_reply> reply) -> dpp::task<void>;
    auto deliver_held(image_job job, std::optional<live_reply> reply) -> dpp::task<void>;
    /// Posts a released image in its channel, answering its /imagine reply.
    auto post_released(image_job job) -> dpp::task<bool>;
    /// Edits the admins' notes about a held image.
    auto answer_notes(const image_job& job, std::string_view outcome) -> dpp::task<void>;
    /// Shows `message` on the reply while it may be edited; false when it
    /// may not.
    auto show(const std::optional<live_reply>& reply, dpp::message message) -> dpp::task<bool>;
    /// The image's bytes and file name: PNG, or WebP when that is too big.
    auto fetch_image(const std::string& image_id) -> dpp::task<std::optional<std::pair<std::string, std::string>>>;

    [[nodiscard]] auto now() const -> std::chrono::sys_seconds;
    [[nodiscard]] auto label(std::string_view model) const -> std::string;

    const imagegen_config* config_;
    laptop_api* api_;
    job_store* jobs_;
    ports::discord_gateway* gateway_;
    ports::clock* clock_;

    mutable std::mutex mutex_;
    std::vector<model_info> models_;
    std::optional<std::chrono::steady_clock::time_point> models_at_;
    bool refreshing_ = false;
    /// The replies still editable, by job, so an answer to a held image
    /// can show on it.
    std::map<std::int64_t, live_reply> live_;
    std::map<dpp::snowflake, std::chrono::steady_clock::time_point> asked_by_user_;
    std::map<dpp::snowflake, std::chrono::steady_clock::time_point> asked_in_guild_;

    std::vector<std::string> gpu_words_;
    /// Last, so it stops before what its work touches goes.
    util::blocking_worker gpu_worker_;
};

} // namespace latibot::imagegen
