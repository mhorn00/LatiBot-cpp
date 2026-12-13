// The laptop's API, as the bot reads and calls it
// (src/modules/imagegen/docs/Image_Generation.md §4).

#include "api.hpp"

#include "mocks/mock_http.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

using namespace latibot::imagegen;
using namespace std::chrono_literals;
using latibot::testing::mock_http;

TEST_CASE("health, models, an accepted job and a job's status are read as the contract has them", "[imagegen]") {
    const auto health = read_health(nlohmann::json::parse(R"({"ok": true, "queue_len": 3, "bot_jobs_pending": 1, "api_version": 1})"));
    REQUIRE(health.has_value());
    CHECK(health->ok);
    CHECK(health->queue_length == 3);
    CHECK(health->bot_jobs_pending == 1);
    CHECK(health->version == 1);
    CHECK_FALSE(health->nsfw_enabled);
    CHECK(read_health(nlohmann::json::parse(R"({"ok": true, "nsfw_enabled": true})"))->nsfw_enabled);
    CHECK(read_models(nlohmann::json::parse(R"([{"id": "m", "nsfw": true}])"))->front().nsfw);
    CHECK(read_job(nlohmann::json::parse(R"({"state": "done", "mode": "nsfw"})"))->mode == "nsfw");

    const auto models = read_models(nlohmann::json::parse(
        R"([{"id": "zimage-turbo", "label": "Z-Image Turbo", "description": "fast", "shapes": ["square", "portrait"]},
            {"id": "plain"}, {"label": "no id, so skipped"}])"));
    REQUIRE(models.has_value());
    REQUIRE(models->size() == 2);
    CHECK(models->front().label == "Z-Image Turbo");
    CHECK(models->front().shapes == std::vector<std::string>{"square", "portrait"});
    // What a model leaves out reads as the plainest it could be.
    CHECK(models->back().label == "plain");
    CHECK(models->back().shapes == std::vector<std::string>{"square"});
    CHECK(read_models(nlohmann::json::parse(R"({"models": []})"))->empty());
    CHECK_FALSE(read_models(nlohmann::json::parse(R"("nope")")).has_value());

    const auto accepted = read_accepted(nlohmann::json::parse(R"({"job_id": "j-1", "queue_position": 2})"));
    REQUIRE(accepted.has_value());
    CHECK(accepted->job_id == "j-1");
    CHECK(accepted->state == job_state::filtering);
    CHECK(accepted->queue_position == 2);
    CHECK_FALSE(read_accepted(nlohmann::json::parse(R"({"queue_position": 2})")).has_value());

    const auto done = read_job(nlohmann::json::parse(
        R"({"state": "done", "image_id": "img-9", "seed": "18446744073709551615", "final_prompt": "a cat, zCat",
            "removed": ["gore"], "loras_added": ["cat-lora"], "progress": 1.0})"));
    REQUIRE(done.has_value());
    CHECK(done->state == job_state::done);
    CHECK(done->seed == "18446744073709551615");
    CHECK(done->removed == std::vector<std::string>{"gore"});
    CHECK(done->loras_added == std::vector<std::string>{"cat-lora"});
    CHECK(done->percent == 100);

    // Progress as a fraction or a percentage.
    CHECK(read_job(nlohmann::json::parse(R"({"state": "running", "progress": 0.4})"))->percent == 40);
    CHECK(read_job(nlohmann::json::parse(R"({"state": "running", "progress": 40})"))->percent == 40);
    CHECK(read_job(nlohmann::json::parse(R"({"state": "running", "progress": null})"))->percent == 0);

    // A state a newer laptop added is still being made, as far as the bot knows.
    const auto newer = read_job(nlohmann::json::parse(R"({"state": "upscaling"})"));
    REQUIRE(newer.has_value());
    CHECK(newer->state == job_state::unknown);
    CHECK(is_pending(newer->state));
    CHECK_FALSE(is_pending(job_state::held));
    CHECK_FALSE(read_job(nlohmann::json::parse(R"({"image_id": "x"})")).has_value());
}

TEST_CASE("generate sends Discord ids and the seed as strings, in sfw mode", "[imagegen]") {
    const nlohmann::json body = generate_body({.model = "zimage-turbo",
                                               .prompt = "a cat",
                                               .shape = "wide",
                                               .seed = "123",
                                               .who = {.user_id = dpp::snowflake{987654321098765432ULL},
                                                       .user_name = "Lati",
                                                       .guild_id = dpp::snowflake{2},
                                                       .channel_id = dpp::snowflake{3}}});
    CHECK(body["mode"] == "sfw");
    CHECK(body["shape"] == "wide");
    CHECK(body["seed"] == "123");
    CHECK(body["requester"]["user_id"] == "987654321098765432");
    CHECK(body["requester"]["guild_id"] == "2");
    CHECK(body["requester"]["channel_id"] == "3");

    CHECK(generate_body({.model = "m", .prompt = "p", .mode = "nsfw"})["mode"] == "nsfw");

    CHECK_FALSE(generate_body({.model = "m", .prompt = "p"}).contains("seed"));
}

TEST_CASE("a refusal says why, and nothing answering is the laptop being off", "[imagegen]") {
    const auto busy =
        read_failure(latibot::ports::http_response{.status = 429, .body = R"({"error": "busy", "message": "full", "retry_after_s": 30})"});
    CHECK(busy.what == api_failure::kind::refused);
    CHECK(busy.code == "busy");
    CHECK(busy.retry_after_seconds == 30);

    const auto shape = read_failure(latibot::ports::http_response{
        .status = 400, .body = R"({"error": "bad_request", "message": "x supports: square", "supported_shapes": ["square"]})"});
    CHECK(shape.supported_shapes == std::vector<std::string>{"square"});

    const auto off = read_failure(std::unexpected(latibot::ports::api_error{.http_status = 0, .message = "connection refused"}));
    CHECK(off.what == api_failure::kind::offline);

    // Not this API's answer at all, such as ComfyUI without the bot's routes.
    const auto stranger = read_failure(latibot::ports::http_response{.status = 404, .body = "Not Found"});
    CHECK(stranger.what == api_failure::kind::bad_reply);

    const auto token = read_failure(latibot::ports::http_response{.status = 401, .body = ""});
    CHECK(token.what == api_failure::kind::refused);
    CHECK(token.code == "unauthorized");
}

TEST_CASE("every call carries the token, to the bot's API under ComfyUI's address", "[imagegen]") {
    mock_http http;
    laptop_api api(http, "http://192.0.2.10:8188/", "secret-token");
    CHECK(api.configured());
    CHECK_FALSE(laptop_api(http, "", "t").configured());
    CHECK_FALSE(laptop_api(http, "http://x", "").configured());

    http.queue(200, R"({"state": "queued", "queue_position": 1})");
    const auto status = api.job("job/with space").sync_wait_for(2s);
    REQUIRE(status.has_value());
    REQUIRE(status->has_value());
    CHECK((*status)->state == job_state::queued);

    REQUIRE(http.requests.size() == 1);
    const auto& sent = http.requests.front();
    CHECK(sent.url == "http://192.0.2.10:8188/t2i/bot/api/jobs/job%2Fwith%20space");
    CHECK(sent.method == latibot::ports::http_method::get);
    CHECK(std::ranges::find(sent.headers, std::pair<std::string, std::string>{"Authorization", "Bearer secret-token"}) !=
          sent.headers.end());

    http.queue(429, R"({"error": "busy", "message": "full", "retry_after_s": 12})");
    const auto refused = api.generate({.model = "m", .prompt = "p"}).sync_wait_for(2s);
    REQUIRE(refused.has_value());
    REQUIRE_FALSE(refused->has_value());
    CHECK(refused->error().code == "busy");
    CHECK(http.requests.back().url == "http://192.0.2.10:8188/t2i/bot/api/generate");
    CHECK(http.requests.back().method == latibot::ports::http_method::post);

    http.queue(200, "\x89PNG...");
    const auto image = api.image("img-1", "png").sync_wait_for(2s);
    REQUIRE(image.has_value());
    REQUIRE(image->has_value());
    CHECK(**image == "\x89PNG...");
    CHECK(http.requests.back().url == "http://192.0.2.10:8188/t2i/bot/api/images/img-1?format=png");

    http.queue(200, "{}");
    CHECK(api.release("j").sync_wait_for(2s)->has_value());
    CHECK(http.requests.back().url == "http://192.0.2.10:8188/t2i/bot/api/jobs/j/release");
}

TEST_CASE("the laptop's own recorded answers read as they should", "[imagegen]") {
    // tests/fixtures/bot_api_examples.json: each key holds [status, body], as
    // the laptop answered on 2026-12-12.
    std::ifstream file(std::filesystem::path(LATIBOT_MODULE_DIR) / "tests" / "fixtures" / "bot_api_examples.json");
    REQUIRE(file.good());
    const nlohmann::json examples = nlohmann::json::parse(file);
    const auto body = [&](std::string_view key) -> const nlohmann::json& { return examples.at(std::string(key)).at(1); };
    const auto answer = [&](std::string_view key) {
        const nlohmann::json& example = examples.at(std::string(key));
        return latibot::ports::result<latibot::ports::http_response>(
            latibot::ports::http_response{.status = example.at(0).get<int>(), .body = example.at(1).dump()});
    };

    const auto health = read_health(body("health"));
    REQUIRE(health.has_value());
    CHECK(health->version == api_version);

    const auto models = read_models(body("models"));
    REQUIRE(models.has_value());
    REQUIRE_FALSE(models->empty());
    CHECK(models->front().shapes.size() == every_shape.size());

    const auto accepted = read_accepted(body("generate_202"));
    REQUIRE(accepted.has_value());
    CHECK(accepted->state == job_state::queued);

    const auto queued = read_job(body("job_queued"));
    REQUIRE(queued.has_value());
    CHECK(queued->state == job_state::queued);
    CHECK(queued->image_id.empty()); // null

    const auto done = read_job(body("job_done"));
    REQUIRE(done.has_value());
    CHECK(done->state == job_state::done);
    CHECK_FALSE(done->image_id.empty());
    CHECK_FALSE(done->removed.empty());

    const auto cancelled = read_job(body("job_failed_cancelled"));
    REQUIRE(cancelled.has_value());
    CHECK(cancelled->state == job_state::failed);
    CHECK(cancelled->error == "cancelled");

    CHECK(read_failure(answer("unauthorized_401")).code == "unauthorized");
    CHECK(read_failure(answer("bad_shape_400")).supported_shapes.size() == every_shape.size());
    CHECK(read_failure(answer("unknown_model_404")).code == "unknown_model");
    CHECK(read_failure(answer("nsfw_403")).code == "nsfw_disabled");
    CHECK(read_failure(answer("blocked_422")).code == "blocked_prompt");
    const auto lost = read_failure(answer("unknown_job_404"));
    CHECK(lost.what == api_failure::kind::refused);
    CHECK(lost.http_status == 404);
}
