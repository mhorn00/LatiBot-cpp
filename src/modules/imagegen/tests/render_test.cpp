// What the module says (src/modules/imagegen/docs/Image_Generation.md §3).

#include "render.hpp"
#include "commands.hpp"

#include "core/ui/paginator.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <vector>

using namespace latibot::imagegen;

namespace {

auto at(std::int64_t seconds) -> std::chrono::sys_seconds {
    return std::chrono::sys_seconds{std::chrono::seconds{seconds}};
}

auto made(std::int64_t id, std::string prompt) -> image_job {
    image_job job;
    job.id = id;
    job.guild_id = dpp::snowflake{1000};
    job.channel_id = dpp::snowflake{50};
    job.user_id = dpp::snowflake{1};
    job.model = "z-image-turbo";
    job.shape = "square";
    job.prompt = std::move(prompt);
    job.state = "done";
    job.created_at = at(1797094800);
    return job;
}

} // namespace

TEST_CASE("where a job is, in words", "[imagegen]") {
    CHECK(describe_progress("submitting", 0, 0) == "sending it to the laptop…");
    CHECK(describe_progress("filtering", 0, 0) == "checking the prompt…");
    CHECK(describe_progress("queued", 0, 0) == "next up…");
    CHECK(describe_progress("queued", 3, 0) == "waiting its turn: 3 ahead of it…");
    CHECK(describe_progress("running", 0, 0) == "making it…");
    CHECK(describe_progress("running", 0, 62) == "making it: 62%");
}

TEST_CASE("the progress reply has a Cancel button for its own job", "[imagegen]") {
    const dpp::message shown = progress_message(made(42, "a fox"), "Z-Image Turbo", "next up…");
    CHECK(shown.content.contains("> a fox"));
    REQUIRE(shown.components.size() == 1);
    REQUIRE(shown.components.front().components.size() == 1);
    const auto state = latibot::ui::decode(shown.components.front().components.front().custom_id);
    REQUIRE(state.has_value());
    CHECK(state->view == cancel_view);
    CHECK(state->argument == "42");
}

TEST_CASE("a prompt is shown as plain words, whatever is in it", "[imagegen]") {
    const std::string text = result_text(made(1, "**bold** @everyone"), "Z-Image Turbo", false);
    CHECK_FALSE(text.contains("**bold**"));
    CHECK(text.contains("Z-Image Turbo · square"));
    CHECK_FALSE(text.contains("adjusted"));
}

TEST_CASE("why someone can't make another yet", "[imagegen]") {
    CHECK(describe_over_cap({.window = "hour", .limit = 10, .free_at = at(100)}) ==
          "that's your 10 images for the hour here; you can ask again <t:100:R>");
    CHECK(describe_over_cap({.window = "at once", .limit = 2, .free_at = std::nullopt}) ==
          "you already have 2 being made; wait for one to finish");
    CHECK(describe_caps({.per_minute = std::nullopt, .per_hour = 10, .per_day = std::nullopt, .at_once = 2}) ==
          "no limit a minute, 10 an hour, no limit a day; 2 at once");
}

TEST_CASE("the laptop's refusals and failures in words", "[imagegen]") {
    CHECK(describe_failure({.what = api_failure::kind::offline}) == offline_text);
    CHECK(describe_failure({.what = api_failure::kind::refused, .code = "busy", .retry_after_seconds = 30}) ==
          "the laptop is busy; try again in about 30 seconds");
    CHECK(describe_failure({.what = api_failure::kind::refused, .code = "bad_request", .supported_shapes = {"square", "portrait"}}) ==
          "that model only makes square, portrait");
    CHECK(describe_job_error("blocked_prompt").contains("blocked"));
    CHECK(describe_job_error("oom").contains("doesn't count"));
}

TEST_CASE("the gallery lists a server's images, newest first as given, with links to them", "[imagegen]") {
    std::vector<image_job> jobs;
    for (std::int64_t id = 12; id >= 1; --id) {
        image_job job = made(id, std::format("prompt {}\nsecond line", id));
        if (id == 12) job.reply_message_id = dpp::snowflake{777};
        jobs.push_back(std::move(job));
    }
    const std::vector<model_info> models{{.id = "z-image-turbo", .label = "Z-Image Turbo", .description = "", .shapes = {"square"}}};

    const dpp::message first = render_gallery(jobs, models, std::nullopt, 0);
    CHECK(first.content.contains("`#12` prompt 12 — Z-Image Turbo"));
    CHECK_FALSE(first.content.contains("second line"));
    CHECK(first.content.contains("https://discord.com/channels/1000/50/777"));
    CHECK_FALSE(first.content.contains("`#2`"));
    CHECK(first.content.contains("Page 1 of 2"));
    REQUIRE(first.components.size() == 1);

    const dpp::message second = render_gallery(jobs, models, dpp::snowflake{1}, 1);
    CHECK(second.content.contains("Images by <@1>"));
    CHECK(second.content.contains("`#2`"));

    CHECK(render_gallery({}, models, std::nullopt, 0).content.contains("None yet"));
}

TEST_CASE("a seed is a whole number that fits in 64 bits", "[imagegen]") {
    CHECK(parse_seed("12345") == "12345");
    CHECK(parse_seed(" 007 ") == "7");
    CHECK(parse_seed("18446744073709551615") == "18446744073709551615");
    CHECK_FALSE(parse_seed("18446744073709551616").has_value());
    CHECK_FALSE(parse_seed("-1").has_value());
    CHECK_FALSE(parse_seed("12a").has_value());
    CHECK_FALSE(parse_seed("").has_value());
}

TEST_CASE("a model is found by its id or its label, whatever the case", "[imagegen]") {
    const std::vector<model_info> models{{.id = "z-image-turbo", .label = "Z-Image Turbo", .description = "", .shapes = {"square"}}};
    CHECK(find_model(models, "Z-IMAGE-TURBO") == &models.front());
    CHECK(find_model(models, "z-image turbo") == &models.front());
    CHECK(find_model(models, "flux") == nullptr);
    CHECK(model_label(models, "z-image-turbo") == "Z-Image Turbo");
    CHECK(model_label(models, "gone") == "gone");
}
