#pragma once

#include "core/ports/http_client.hpp"

#include <dpp/coro/task.h>
#include <dpp/snowflake.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::imagegen {

// The laptop's API for the bot, version 1
// (src/modules/imagegen/docs/Image_Generation.md §4): ComfyUI's own server,
// under /t2i/bot/api, with a bearer token. The laptop builds the workflow,
// filters the prompt and keeps the images; the bot only asks.

/// The version of the API this bot speaks; `health` says the laptop's.
inline constexpr int api_version = 1;

/// The shapes an image can be, which `/models` says each model offers.
inline constexpr std::array<std::string_view, 4> every_shape{"square", "portrait", "landscape", "wide"};

/// Where a job is. `unknown` is a state a newer laptop added, which is read
/// as still being made.
enum class job_state : std::uint8_t { filtering, queued, running, done, failed, held, released, discarded, unknown };

[[nodiscard]] auto to_string(job_state state) -> std::string_view;
[[nodiscard]] auto parse_job_state(std::string_view text) -> job_state;

/// Whether a job in `state` is still being made: filtering, queued, running.
[[nodiscard]] auto is_pending(job_state state) -> bool;

struct health_report {
    bool ok = false;
    /// Bot jobs only: the owner's own never show.
    int queue_length = 0;
    int bot_jobs_pending = 0;
    int version = 0;
    /// The owner's switch for NSFW mode, on the laptop's own page.
    bool nsfw_enabled = false;
};

struct model_info {
    /// A slug fixed when the preset was made: what the bot sends and keeps.
    std::string id{};
    std::string label{};
    std::string description{};
    /// Which of `every_shape` it makes.
    std::vector<std::string> shapes{};
    /// Whether it may be asked for in NSFW mode.
    bool nsfw = false;
};

/// Who asked, for the laptop's gallery and its logs.
struct requester {
    dpp::snowflake user_id{};
    std::string user_name{};
    dpp::snowflake guild_id{};
    dpp::snowflake channel_id{};
};

struct generate_request {
    std::string model{};
    std::string prompt{};
    std::string shape = "square";
    /// Digits; nothing for the laptop to choose.
    std::optional<std::string> seed{};
    /// "sfw", or "nsfw" where the bot allowed it (§2.4).
    std::string mode = "sfw";
    requester who{};
};

/// The laptop took the job.
struct accepted_job {
    std::string job_id{};
    /// Filtering, or queued when the laptop filtered it at once.
    job_state state = job_state::filtering;
    int queue_position = 0;
};

struct job_status {
    job_state state = job_state::unknown;
    /// Bot jobs ahead of it.
    int queue_position = 0;
    /// 0 to 100 while running.
    int percent = 0;
    std::string image_id{};
    std::string seed{};
    /// The prompt as made, once filtered: with what the filter took out and
    /// the tags it added. For the log and the owner, never shown in Discord.
    std::string final_prompt{};
    std::vector<std::string> removed{};
    std::vector<std::string> loras_added{};
    /// Why it failed: oom, comfy_error, cancelled, restarted, timeout or
    /// blocked_prompt; empty otherwise.
    std::string error{};
    std::string message{};
    /// "sfw" or "nsfw".
    std::string mode{};
};

/// Why a call came to nothing.
struct api_failure {
    enum class kind : std::uint8_t {
        /// Nothing answered: ComfyUI is off, which it often is while the
        /// LLM gateway has the GPU.
        offline,
        /// It answered with an error of its own: `code` says which.
        refused,
        /// It answered with something that isn't the API.
        bad_reply,
    };

    kind what = kind::offline;
    int http_status = 0;
    /// unauthorized, bad_request, unknown_model, nsfw_disabled,
    /// blocked_prompt or busy, from the laptop; empty when it said none.
    std::string code{};
    std::string message{};
    std::optional<int> retry_after_seconds{};
    /// For a shape the model doesn't make.
    std::vector<std::string> supported_shapes{};
};

template <typename T>
using api_result = std::expected<T, api_failure>;

// Reading the laptop's answers. Pure, so a test reads recorded ones.

[[nodiscard]] auto read_health(const nlohmann::json& body) -> std::optional<health_report>;
[[nodiscard]] auto read_models(const nlohmann::json& body) -> std::optional<std::vector<model_info>>;
[[nodiscard]] auto read_accepted(const nlohmann::json& body) -> std::optional<accepted_job>;
[[nodiscard]] auto read_job(const nlohmann::json& body) -> std::optional<job_status>;

/// What a non-2xx answer, or a failed call, says.
[[nodiscard]] auto read_failure(const ports::result<ports::http_response>& answer) -> api_failure;

/// The body `generate` sends. Discord ids and the seed go as strings: they
/// are past what a JavaScript number holds.
[[nodiscard]] auto generate_body(const generate_request& request) -> nlohmann::json;

/// `text` made safe for one segment of a URL's path, or its query.
[[nodiscard]] auto url_encoded(std::string_view text) -> std::string;

/// The laptop's API, over the bot's HTTP client.
class laptop_api {
public:
    /// `base_url` is ComfyUI's, such as `http://192.0.2.10:8188`.
    laptop_api(ports::http_client& http, std::string base_url, std::string token);

    /// Whether there is a laptop to ask: a URL and a token.
    [[nodiscard]] auto configured() const -> bool { return !base_.empty() && !token_.empty(); }

    auto health() -> dpp::task<api_result<health_report>>;
    auto models() -> dpp::task<api_result<std::vector<model_info>>>;
    auto generate(generate_request request) -> dpp::task<api_result<accepted_job>>;
    auto job(std::string job_id) -> dpp::task<api_result<job_status>>;
    /// Done when the laptop took it; the job's state then says what came of it.
    auto cancel(std::string job_id) -> dpp::task<api_result<void>>;
    /// A finished image's bytes, as PNG or WebP.
    auto image(std::string image_id, std::string_view format) -> dpp::task<api_result<std::string>>;
    /// A held image, only for the admins' DM.
    auto held_image(std::string job_id) -> dpp::task<api_result<std::string>>;
    auto release(std::string job_id) -> dpp::task<api_result<void>>;
    auto discard(std::string job_id) -> dpp::task<api_result<void>>;

private:
    auto call(ports::http_method method, std::string path, std::string body) -> dpp::task<api_result<ports::http_response>>;
    auto call_json(ports::http_method method, std::string path, std::string body) -> dpp::task<api_result<nlohmann::json>>;
    auto action(std::string path) -> dpp::task<api_result<void>>;
    auto bytes(std::string path) -> dpp::task<api_result<std::string>>;

    ports::http_client* http_;
    std::string base_;
    std::string token_;
};

} // namespace latibot::imagegen
