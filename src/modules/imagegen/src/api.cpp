#include "api.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace latibot::imagegen {
namespace {

constexpr std::string_view api_path = "/t2i/bot/api";

/// A string field, or empty. Numbers are read as their digits too, so an id
/// or a seed the laptop sent as a number still arrives whole.
auto text_field(const nlohmann::json& body, std::string_view key) -> std::string {
    const auto found = body.find(key);
    if (found == body.end()) return {};
    if (found->is_string()) return found->get<std::string>();
    if (found->is_number_unsigned()) return std::to_string(found->get<std::uint64_t>());
    if (found->is_number_integer()) return std::to_string(found->get<std::int64_t>());
    return {};
}

auto int_field(const nlohmann::json& body, std::string_view key) -> std::optional<int> {
    const auto found = body.find(key);
    if (found == body.end() || !found->is_number()) return std::nullopt;
    const double value = found->get<double>();
    if (!std::isfinite(value)) return std::nullopt;
    return static_cast<int>(std::clamp(value, -1e9, 1e9));
}

auto strings_field(const nlohmann::json& body, std::string_view key) -> std::vector<std::string> {
    std::vector<std::string> read;
    const auto found = body.find(key);
    if (found == body.end() || !found->is_array()) return read;
    for (const nlohmann::json& each : *found) {
        if (each.is_string()) read.push_back(each.get<std::string>());
    }
    return read;
}

auto bool_field(const nlohmann::json& body, std::string_view key) -> bool {
    const auto found = body.find(key);
    return found != body.end() && found->is_boolean() && found->get<bool>();
}

auto parsed(std::string_view text) -> std::optional<nlohmann::json> {
    nlohmann::json body = nlohmann::json::parse(text, nullptr, false);
    if (body.is_discarded()) return std::nullopt;
    return body;
}

auto bad_reply(int status, std::string message) -> api_failure {
    return {.what = api_failure::kind::bad_reply,
            .http_status = status,
            .code = {},
            .message = std::move(message),
            .retry_after_seconds = std::nullopt,
            .supported_shapes = {}};
}

auto is_unreserved(char each) -> bool {
    const auto byte = static_cast<unsigned char>(each);
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || each == '-' || each == '_' ||
           each == '.' || each == '~';
}

} // namespace

auto to_string(job_state state) -> std::string_view {
    switch (state) {
    case job_state::filtering:
        return "filtering";
    case job_state::queued:
        return "queued";
    case job_state::running:
        return "running";
    case job_state::done:
        return "done";
    case job_state::failed:
        return "failed";
    case job_state::held:
        return "held";
    case job_state::released:
        return "released";
    case job_state::discarded:
        return "discarded";
    case job_state::unknown:
        return "unknown";
    }
    return "unknown";
}

auto parse_job_state(std::string_view text) -> job_state {
    for (const job_state state : {job_state::filtering, job_state::queued, job_state::running, job_state::done, job_state::failed,
                                  job_state::held, job_state::released, job_state::discarded}) {
        if (text == to_string(state)) return state;
    }
    return job_state::unknown;
}

auto is_pending(job_state state) -> bool {
    return state == job_state::filtering || state == job_state::queued || state == job_state::running || state == job_state::unknown;
}

auto read_health(const nlohmann::json& body) -> std::optional<health_report> {
    if (!body.is_object()) return std::nullopt;
    return health_report{.ok = bool_field(body, "ok"),
                         .queue_length = int_field(body, "queue_len").value_or(0),
                         .bot_jobs_pending = int_field(body, "bot_jobs_pending").value_or(0),
                         .version = int_field(body, "api_version").value_or(0),
                         .nsfw_enabled = bool_field(body, "nsfw_enabled")};
}

auto read_models(const nlohmann::json& body) -> std::optional<std::vector<model_info>> {
    // A list, or an object holding one under "models".
    const nlohmann::json* list = &body;
    if (body.is_object() && body.contains("models")) list = &body["models"];
    if (!list->is_array()) return std::nullopt;

    std::vector<model_info> models;
    for (const nlohmann::json& each : *list) {
        if (!each.is_object()) continue;
        model_info model{.id = text_field(each, "id"),
                         .label = text_field(each, "label"),
                         .description = text_field(each, "description"),
                         .shapes = strings_field(each, "shapes"),
                         .nsfw = bool_field(each, "nsfw")};
        if (model.id.empty()) continue;
        if (model.label.empty()) model.label = model.id;
        if (model.shapes.empty()) model.shapes = {"square"};
        models.push_back(std::move(model));
    }
    return models;
}

auto read_accepted(const nlohmann::json& body) -> std::optional<accepted_job> {
    if (!body.is_object()) return std::nullopt;
    accepted_job accepted{.job_id = text_field(body, "job_id"),
                          .state = parse_job_state(text_field(body, "state")),
                          .queue_position = int_field(body, "queue_position").value_or(0)};
    // Before the filter is a job of its own, the laptop says none.
    if (accepted.state == job_state::unknown) accepted.state = job_state::filtering;
    if (accepted.job_id.empty()) return std::nullopt;
    return accepted;
}

auto read_job(const nlohmann::json& body) -> std::optional<job_status> {
    if (!body.is_object() || !body.contains("state")) return std::nullopt;

    job_status status;
    status.state = parse_job_state(text_field(body, "state"));
    status.queue_position = int_field(body, "queue_position").value_or(0);

    // 0 to 1, or null while the model loads. A number past 1 is read as a
    // percentage already.
    if (const auto found = body.find("progress"); found != body.end() && found->is_number()) {
        const double progress = found->get<double>();
        if (std::isfinite(progress)) {
            const double percent = progress <= 1.0 ? progress * 100.0 : progress;
            status.percent = static_cast<int>(std::clamp(percent, 0.0, 100.0));
        }
    }

    status.image_id = text_field(body, "image_id");
    status.seed = text_field(body, "seed");
    status.final_prompt = text_field(body, "final_prompt");
    status.removed = strings_field(body, "removed");
    status.loras_added = strings_field(body, "loras_added");
    status.error = text_field(body, "error");
    status.message = text_field(body, "message");
    status.mode = text_field(body, "mode");
    return status;
}

auto read_failure(const ports::result<ports::http_response>& answer) -> api_failure {
    if (!answer) {
        return {.what = api_failure::kind::offline,
                .http_status = answer.error().http_status,
                .code = {},
                .message = answer.error().message,
                .retry_after_seconds = std::nullopt,
                .supported_shapes = {}};
    }

    api_failure failure{.what = api_failure::kind::refused,
                        .http_status = answer->status,
                        .code = {},
                        .message = {},
                        .retry_after_seconds = std::nullopt,
                        .supported_shapes = {}};
    if (const auto body = parsed(answer->body); body && body->is_object()) {
        failure.code = text_field(*body, "error");
        failure.message = text_field(*body, "message");
        failure.retry_after_seconds = int_field(*body, "retry_after_s");
        failure.supported_shapes = strings_field(*body, "supported_shapes");
    }
    // A proxy's page, or ComfyUI's own 404 for a route the laptop has not
    // got: an answer, but not this API's.
    if (failure.code.empty()) {
        failure.what = answer->status == 401 ? api_failure::kind::refused : api_failure::kind::bad_reply;
        if (answer->status == 401) failure.code = "unauthorized";
        if (failure.message.empty()) failure.message = std::format("HTTP {}", answer->status);
    }
    return failure;
}

auto generate_body(const generate_request& request) -> nlohmann::json {
    nlohmann::json body{{"model", request.model},
                        {"prompt", request.prompt},
                        {"shape", request.shape},
                        {"mode", request.mode},
                        {"requester",
                         {{"user_id", request.who.user_id.str()},
                          {"user_name", request.who.user_name},
                          {"guild_id", request.who.guild_id.str()},
                          {"channel_id", request.who.channel_id.str()}}}};
    if (request.seed) body["seed"] = *request.seed;
    return body;
}

auto url_encoded(std::string_view text) -> std::string {
    std::string encoded;
    for (const char each : text) {
        if (is_unreserved(each)) {
            encoded.push_back(each);
        } else {
            encoded += std::format("%{:02X}", static_cast<unsigned char>(each));
        }
    }
    return encoded;
}

// --------------------------------------------------------------------------

laptop_api::laptop_api(ports::http_client& http, std::string base_url, std::string token)
    : http_(&http), base_(std::move(base_url)), token_(std::move(token)) {
    while (base_.ends_with('/'))
        base_.pop_back();
}

auto laptop_api::call(ports::http_method method, std::string path, std::string body) -> dpp::task<api_result<ports::http_response>> {
    ports::http_request request{.url = std::format("{}{}{}", base_, api_path, path),
                                .method = method,
                                .body = std::move(body),
                                .content_type = "application/json",
                                .headers = {}};
    request.headers.emplace_back("Authorization", "Bearer " + token_);
    request.headers.emplace_back("Accept", "application/json");

    const ports::result<ports::http_response> answer = co_await http_->send(std::move(request));
    if (!answer || answer->status < 200 || answer->status >= 300) co_return std::unexpected(read_failure(answer));
    co_return *answer;
}

auto laptop_api::call_json(ports::http_method method, std::string path, std::string body) -> dpp::task<api_result<nlohmann::json>> {
    auto answer = co_await call(method, std::move(path), std::move(body));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    auto read = parsed(answer->body);
    if (!read) co_return std::unexpected(bad_reply(answer->status, "the answer wasn't JSON"));
    co_return std::move(*read);
}

auto laptop_api::health() -> dpp::task<api_result<health_report>> {
    auto body = co_await call_json(ports::http_method::get, "/health", {});
    if (!body) co_return std::unexpected(std::move(body.error()));
    auto read = read_health(*body);
    if (!read) co_return std::unexpected(bad_reply(200, "health didn't say how it is"));
    co_return *read;
}

auto laptop_api::models() -> dpp::task<api_result<std::vector<model_info>>> {
    auto body = co_await call_json(ports::http_method::get, "/models", {});
    if (!body) co_return std::unexpected(std::move(body.error()));
    auto read = read_models(*body);
    if (!read) co_return std::unexpected(bad_reply(200, "models wasn't a list"));
    co_return std::move(*read);
}

auto laptop_api::generate(generate_request request) -> dpp::task<api_result<accepted_job>> {
    auto body = co_await call_json(ports::http_method::post, "/generate", generate_body(request).dump());
    if (!body) co_return std::unexpected(std::move(body.error()));
    auto read = read_accepted(*body);
    if (!read) co_return std::unexpected(bad_reply(202, "generate didn't give a job id"));
    co_return std::move(*read);
}

auto laptop_api::job(std::string job_id) -> dpp::task<api_result<job_status>> {
    auto body = co_await call_json(ports::http_method::get, "/jobs/" + url_encoded(job_id), {});
    if (!body) co_return std::unexpected(std::move(body.error()));
    auto read = read_job(*body);
    if (!read) co_return std::unexpected(bad_reply(200, "the job had no state"));
    co_return std::move(*read);
}

auto laptop_api::action(std::string path) -> dpp::task<api_result<void>> {
    auto answer = co_await call(ports::http_method::post, std::move(path), "{}");
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    co_return api_result<void>{};
}

auto laptop_api::cancel(std::string job_id) -> dpp::task<api_result<void>> {
    co_return co_await action(std::format("/jobs/{}/cancel", url_encoded(job_id)));
}

auto laptop_api::release(std::string job_id) -> dpp::task<api_result<void>> {
    co_return co_await action(std::format("/jobs/{}/release", url_encoded(job_id)));
}

auto laptop_api::discard(std::string job_id) -> dpp::task<api_result<void>> {
    co_return co_await action(std::format("/jobs/{}/discard", url_encoded(job_id)));
}

auto laptop_api::bytes(std::string path) -> dpp::task<api_result<std::string>> {
    auto answer = co_await call(ports::http_method::get, std::move(path), {});
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (answer->body.empty()) co_return std::unexpected(bad_reply(answer->status, "the image was empty"));
    co_return std::move(answer->body);
}

auto laptop_api::image(std::string image_id, std::string_view format) -> dpp::task<api_result<std::string>> {
    co_return co_await bytes(std::format("/images/{}?format={}", url_encoded(image_id), url_encoded(format)));
}

auto laptop_api::held_image(std::string job_id) -> dpp::task<api_result<std::string>> {
    co_return co_await bytes(std::format("/jobs/{}/image", url_encoded(job_id)));
}

} // namespace latibot::imagegen
