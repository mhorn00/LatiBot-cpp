// An image from /imagine to the channel, against a laptop and a Discord
// that are both stand-ins (src/modules/imagegen/docs/Image_Generation.md §3).

#include "service.hpp"

#include "core/db/database.hpp"
#include "core/db/schema_versions.hpp"

#include "mocks/mock_clock.hpp"
#include "mocks/mock_discord.hpp"
#include "mocks/mock_http.hpp"
#include "support/finished_within.hpp"
#include "support/schema.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <format>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace latibot::imagegen;
using namespace std::chrono_literals;

namespace {

constexpr dpp::snowflake guild{1000};
constexpr dpp::snowflake channel{50};
constexpr dpp::snowflake alice{1};
constexpr dpp::snowflake admin{9};

constexpr std::string_view png = "\x89PNG\r\n\x1a\nimage bytes";

struct service_fixture {
    latibot::db::database db{":memory:"};
    latibot::testing::mock_http http;
    latibot::testing::mock_discord discord;
    latibot::testing::mock_clock clock;
    imagegen_config config{.url = "http://laptop:8188", .poll_seconds = 2, .gpu_command = "", .gpu_hours = 1};
    laptop_api api{http, config.url, "token"};
    job_store jobs{db};
    image_service service{config, api, jobs, discord, clock};
    std::vector<std::pair<dpp::snowflake, dpp::message>> direct_messages;

    service_fixture() {
        latibot::testing::create_schema(db);
        latibot::db::apply_schema(db, {.module = "imagegen", .steps = imagegen_steps()});
        service.sleep = [this](std::chrono::seconds wait) -> dpp::task<void> {
            clock.advance(wait);
            co_return;
        };
        service.direct_message = [this](dpp::snowflake user, dpp::message message) -> dpp::task<latibot::ports::result<dpp::message>> {
            message.channel_id = dpp::snowflake{800};
            message.id = dpp::snowflake{900 + direct_messages.size()};
            direct_messages.emplace_back(user, message);
            co_return message;
        };
        service.admins = {admin};
    }

    /// A job alice asked for, written down as /imagine does.
    auto reserve(std::string prompt = "a red fox", std::string mode = "sfw") -> std::int64_t {
        image_job job;
        job.mode = std::move(mode);
        job.guild_id = guild;
        job.channel_id = channel;
        job.user_id = alice;
        job.model = "z-image-turbo";
        job.shape = "square";
        job.prompt = std::move(prompt);
        const auto made = jobs.reserve(job, caps{}, std::chrono::floor<std::chrono::seconds>(clock.now()));
        const std::int64_t id = std::get<reserved>(made).id;
        jobs.set_reply(id, dpp::snowflake{555});
        return id;
    }

    auto live() const -> live_reply {
        return {.application_id = dpp::snowflake{7}, .token = "interaction-token", .until = clock.steady_now() + 14min};
    }

    auto submit(std::int64_t row) -> submit_outcome { return *service.submit(row, "Lati").sync_wait_for(2s); }
    auto follow(std::int64_t row, std::optional<live_reply> reply) -> void { service.follow(row, std::move(reply)).sync_wait_for(2s); }
};

auto job_body(std::string_view state, std::string extra = {}) -> std::string {
    return std::format(R"({{"job_id": "laptop-1", "state": "{}"{}}})", state, extra);
}

} // namespace

TEST_CASE("an image is followed to the end, and shown where /imagine was answered", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();

    test.http.queue(202, R"({"job_id": "laptop-1", "state": "queued", "queue_position": 1, "final_prompt": "a red fox", "removed": []})");
    const submit_outcome submitted = test.submit(row);
    CHECK(submitted.taken);
    CHECK(submitted.reply.content.contains("1 ahead"));
    CHECK(test.jobs.find(row)->job_id == "laptop-1");

    test.http.queue(200, job_body("running", R"(, "progress": 0.5)"));
    test.http.queue(200,
                    job_body("done", R"(, "image_id": "img-1", "seed": "12345", "final_prompt": "a red fox, photo", "removed": ["nsfw"])"));
    test.http.queue(200, std::string(png));
    test.follow(row, test.live());

    REQUIRE(test.discord.interaction_edits.size() == 2);
    CHECK(test.discord.interaction_edits[0].first == "interaction-token");
    CHECK(test.discord.interaction_edits[0].second.content.contains("50%"));
    const dpp::message& made = test.discord.interaction_edits[1].second;
    REQUIRE(made.file_data.size() == 1);
    CHECK(made.file_data.front().name == std::format("image-{}.png", row));
    CHECK(made.content.contains("a red fox"));
    CHECK(made.content.contains("seed 12345"));
    // What the filter took out shows only as a note, never the words.
    CHECK(made.content.contains("adjusted"));
    CHECK_FALSE(made.content.contains("nsfw"));
    CHECK_FALSE(made.content.contains("photo"));
    CHECK(test.discord.sent.empty());

    const image_job kept = *test.jobs.find(row);
    CHECK(kept.state == "done");
    CHECK(kept.counts);
    CHECK(kept.final_prompt == "a red fox, photo");
    CHECK(kept.image_id == "img-1");
    CHECK(test.http.requests.back().url == "http://laptop:8188/t2i/bot/api/images/img-1?format=png");
}

TEST_CASE("an image that finishes after the reply can be edited is posted in the channel", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();
    test.http.queue(202, R"({"job_id": "laptop-1", "state": "queued", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);

    // Followed again after a restart: no reply to edit at all.
    test.http.queue(200, job_body("done", R"(, "image_id": "img-1")"));
    test.http.queue(200, std::string(png));
    test.follow(row, std::nullopt);

    CHECK(test.discord.interaction_edits.empty());
    REQUIRE(test.discord.sent.size() == 1);
    const dpp::message& posted = test.discord.sent.front();
    CHECK(posted.channel_id == channel);
    CHECK(posted.message_reference.message_id == dpp::snowflake{555});
    CHECK(posted.content.starts_with("<@1>, your image is ready"));
    CHECK(posted.file_data.size() == 1);
}

TEST_CASE("a refusal before the laptop took it is forgotten, but a blocked prompt counts", "[imagegen]") {
    service_fixture test;

    const std::int64_t busy = test.reserve();
    test.http.queue(429, R"({"error": "busy", "message": "full", "retry_after_s": 20})");
    const submit_outcome refused = test.submit(busy);
    CHECK_FALSE(refused.taken);
    CHECK(refused.reply.content.contains("20 seconds"));
    CHECK_FALSE(test.jobs.find(busy).has_value());

    const std::int64_t blocked = test.reserve("something bad");
    test.http.queue(422, R"({"error": "blocked_prompt", "message": "Nothing usable was left after the filter."})");
    CHECK_FALSE(test.submit(blocked).taken);
    REQUIRE(test.jobs.find(blocked).has_value());
    CHECK(test.jobs.find(blocked)->state == "failed");
    CHECK(test.jobs.find(blocked)->counts);

    const std::int64_t off = test.reserve();
    test.http.queue_error("connection refused");
    const submit_outcome offline = test.submit(off);
    CHECK(offline.offline);
    CHECK_FALSE(test.jobs.find(off).has_value());
}

TEST_CASE("a failure the laptop caused gives the slot back, and the laptop being off is waited out", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();
    test.http.queue(202, R"({"job_id": "laptop-1", "state": "queued", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);

    test.http.queue_error("connection refused");
    test.http.queue_error("connection refused");
    test.http.queue(200, job_body("failed", R"(, "error": "restarted", "message": "ComfyUI restarted")"));
    test.follow(row, test.live());

    CHECK(test.jobs.find(row)->state == "failed");
    CHECK_FALSE(test.jobs.find(row)->counts);
    REQUIRE_FALSE(test.discord.interaction_edits.empty());
    CHECK(test.discord.interaction_edits.back().second.content.contains("restarted"));
}

TEST_CASE("a job the laptop no longer knows is given up on", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();
    test.http.queue(202, R"({"job_id": "laptop-1", "state": "queued", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);

    test.http.queue(404, R"({"error": "not_found", "message": "No such job."})");
    test.follow(row, test.live());
    CHECK(test.jobs.find(row)->error == "lost");
    CHECK_FALSE(test.jobs.find(row)->counts);
}

TEST_CASE("a held image gives the slot back, tells the admins, and is posted when one releases it", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();
    test.http.queue(202, R"({"job_id": "laptop-1", "state": "queued", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);

    test.http.queue(200, job_body("held", R"(, "final_prompt": "a red fox, zFox")"));
    test.http.queue(200, std::string(png)); // the held image, for the admins
    test.follow(row, test.live());

    CHECK(test.jobs.find(row)->state == "held");
    CHECK_FALSE(test.jobs.find(row)->counts);
    CHECK(test.discord.interaction_edits.back().second.content.contains("held"));
    REQUIRE(test.direct_messages.size() == 1);
    CHECK(test.direct_messages.front().first == admin);
    const dpp::message& note = test.direct_messages.front().second;
    REQUIRE(note.file_data.size() == 1);
    CHECK(note.file_data.front().name.starts_with("SPOILER_"));
    CHECK(note.content.contains("zFox")); // The admins see what was made.
    CHECK(test.jobs.notes(row).size() == 1);

    // Only the admins may answer it.
    CHECK(test.service.release(row, alice).sync_wait_for(2s) == "only the bot's trusted users can release a held image");

    test.http.queue(200, "{}");                                             // release
    test.http.queue(200, job_body("released", R"(, "image_id": "img-1")")); // what it is now
    test.http.queue(200, std::string(png));                                 // the image
    CHECK(test.service.release(row, admin).sync_wait_for(2s) == "released, and posted");

    CHECK(test.jobs.find(row)->state == "released");
    CHECK(test.jobs.find(row)->counts);
    // Still within the reply's 15 minutes: shown there.
    REQUIRE(test.discord.interaction_edits.back().second.file_data.size() == 1);
    // And the admins' note says who released it.
    REQUIRE(test.discord.edited.size() == 1);
    CHECK(test.discord.edited.front().id == dpp::snowflake{900});
    CHECK(test.discord.edited.front().content.contains("released by <@9>"));
    CHECK(test.discord.edited.front().components.empty());

    CHECK(test.service.discard(row, admin).sync_wait_for(2s) == "it's released already");
}

TEST_CASE("a held image released from the laptop's gallery is found by the held check", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();
    image_job job = *test.jobs.find(row);
    test.jobs.taken(row, "laptop-1", std::chrono::floor<std::chrono::seconds>(test.clock.now()));
    job = *test.jobs.find(row);
    job.state = "held";
    job.counts = false;
    test.jobs.update(job, std::chrono::floor<std::chrono::seconds>(test.clock.now()));

    test.http.queue(200, job_body("released", R"(, "image_id": "img-1")"));
    test.http.queue(200, std::string(png));
    test.service.check_held().sync_wait_for(2s);

    CHECK(test.jobs.find(row)->state == "released");
    REQUIRE(test.discord.sent.size() == 1);
    CHECK(test.discord.sent.front().content.contains("an admin released your image"));
}

TEST_CASE("only whoever asked, or somebody who manages the server, may cancel", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve();
    CHECK(test.service.cancel(row, alice, false).sync_wait_for(2s) == "it hasn't reached the laptop yet; try again in a moment");

    test.http.queue(202, R"({"job_id": "laptop-1", "state": "queued", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);
    CHECK(test.service.cancel(row, dpp::snowflake{3}, false).sync_wait_for(2s) == "only whoever asked for it can cancel it");

    test.http.queue(200, job_body("failed", R"(, "error": "cancelled")"));
    CHECK(test.service.cancel(row, dpp::snowflake{3}, true).sync_wait_for(2s) == "cancelling it…");
    CHECK(test.http.requests.back().url == "http://laptop:8188/t2i/bot/api/jobs/laptop-1/cancel");
}

TEST_CASE("after a restart, what was being made is followed again, and what never reached the laptop is let go", "[imagegen]") {
    service_fixture test;
    const std::int64_t never_sent = test.reserve();
    const std::int64_t sent = test.reserve();
    test.jobs.taken(sent, "laptop-2", std::chrono::floor<std::chrono::seconds>(test.clock.now()));

    // A task starts as it is made, so the follow runs at once: the laptop
    // says it was cancelled, which ends it there.
    test.http.queue(200, R"({"job_id": "laptop-2", "state": "failed", "error": "cancelled"})");
    std::vector<std::string> followed;
    test.service.resume([&](dpp::task<void> work, std::string what) {
        static_cast<void>(work.sync_wait_for(2s));
        followed.push_back(std::move(what));
    });

    CHECK(followed == std::vector<std::string>{std::format("following image {}", sent)});
    CHECK(test.jobs.find(sent)->error == "cancelled");
    CHECK(test.jobs.find(never_sent)->state == "failed");
    CHECK_FALSE(test.jobs.find(never_sent)->counts);
}

TEST_CASE("the GPU switch runs the configured command with the action in it", "[imagegen]") {
    service_fixture test;
    test.config.gpu_command = "/usr/bin/ssh -i key user@laptop {action}";
    image_service switching(test.config, test.api, test.jobs, test.discord, test.clock);
    REQUIRE(switching.has_gpu_switch());

    std::vector<std::string> ran;
    switching.run_program = [&](const latibot::util::program& program) {
        ran = program.arguments;
        return latibot::util::run_result{
            .exit_code = 0,
            .output = R"({"mode":"image","until":"2026-12-12T18:00:00+01:00","comfy":"running","queue":0,"by":"bot"})",
            .errors = "",
            .timed_out = false};
    };
    // Run on the switch's own thread.
    const auto outcome = latibot::testing::finished_within(switching.gpu(gpu_action_on(2)), 5s);
    REQUIRE(outcome.has_value());
    CHECK(outcome->what == gpu_outcome::kind::done);
    CHECK(ran == std::vector<std::string>{"-i", "key", "user@laptop", "on 2"});

    CHECK_FALSE(test.service.has_gpu_switch());
}

TEST_CASE("asking the admins is once a half hour, for a person and for a server", "[imagegen]") {
    service_fixture test;
    CHECK(test.service.may_ask(guild, alice));
    CHECK_FALSE(test.service.may_ask(guild, alice));
    CHECK_FALSE(test.service.may_ask(guild, dpp::snowflake{3}));
    CHECK_FALSE(test.service.may_ask(dpp::snowflake{2000}, alice));
    CHECK(test.service.may_ask(dpp::snowflake{2000}, dpp::snowflake{3}));
    test.clock.advance(31min);
    CHECK(test.service.may_ask(guild, alice));
}

TEST_CASE("an NSFW image is sent as a spoiler, and asked for in NSFW mode", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve("something adult", "nsfw");
    test.http.queue(202, R"({"job_id": "laptop-1", "state": "filtering", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);
    CHECK(nlohmann::json::parse(test.http.requests.front().body)["mode"] == "nsfw");

    test.http.queue(200, job_body("done", R"(, "image_id": "img-1", "mode": "nsfw")"));
    test.http.queue(200, std::string(png));
    test.follow(row, test.live());

    const dpp::message& made = test.discord.interaction_edits.back().second;
    REQUIRE(made.file_data.size() == 1);
    CHECK(made.file_data.front().name == std::format("SPOILER_image-{}.png", row));
}

TEST_CASE("an NSFW image held as possibly showing a minor never reaches Discord", "[imagegen]") {
    service_fixture test;
    const std::int64_t row = test.reserve("something adult", "nsfw");
    test.http.queue(202, R"({"job_id": "laptop-1", "state": "filtering", "queue_position": 0})");
    REQUIRE(test.submit(row).taken);

    const std::size_t asked_before = test.http.requests.size();
    test.http.queue(200, job_body("held", R"(, "mode": "nsfw")"));
    test.follow(row, test.live());

    // Only the job was asked after: the held image itself never was.
    CHECK(test.http.requests.size() == asked_before + 1);
    REQUIRE(test.direct_messages.size() == 1);
    const dpp::message& note = test.direct_messages.front().second;
    CHECK(note.file_data.empty());
    CHECK(note.content.contains("may show a minor"));
    REQUIRE(note.components.size() == 1);
    REQUIRE(note.components.front().components.size() == 1);
    CHECK(note.components.front().components.front().label == "Discard");

    // And it can't be released from Discord, even by an admin.
    CHECK(test.service.release(row, admin).sync_wait_for(2s) ==
          "that one can only be released from the laptop's page, once somebody has looked at it there");
    CHECK(test.jobs.find(row)->state == "held");

    test.http.queue(200, "{}");
    CHECK(test.service.discard(row, admin).sync_wait_for(2s) == "discarded");
}
