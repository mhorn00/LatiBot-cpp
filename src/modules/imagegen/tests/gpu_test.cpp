// The laptop's GPU switch, bot_gpu.ps1, as the bot reads what it says
// (src/modules/imagegen/docs/Image_Generation.md §7).

#include "gpu.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

using namespace latibot::imagegen;
using latibot::util::run_result;

namespace {

auto at(std::int64_t seconds) -> std::chrono::sys_seconds {
    return std::chrono::sys_seconds{std::chrono::seconds{seconds}};
}

} // namespace

TEST_CASE("an ISO-8601 time is read with its offset", "[imagegen]") {
    // 2026-12-12T17:00:00Z is 1797094800.
    CHECK(read_iso_time("2026-12-12T17:00:00Z") == at(1797094800));
    CHECK(read_iso_time("2026-12-12T18:00:00+01:00") == at(1797094800));
    CHECK(read_iso_time("2026-12-12T12:00:00-0500") == at(1797094800));
    CHECK(read_iso_time("2026-12-12T18:00:00.1234567+01:00") == at(1797094800));

    CHECK_FALSE(read_iso_time("2026-12-12T18:00:00").has_value()); // No offset: not a moment.
    CHECK_FALSE(read_iso_time("2026-13-12T18:00:00Z").has_value());
    CHECK_FALSE(read_iso_time("tomorrow").has_value());
    CHECK_FALSE(read_iso_time("2026-12-12T18:00:00+01:00x").has_value());
}

TEST_CASE("the status line says who has the GPU, and until when", "[imagegen]") {
    const auto image = read_gpu_status(R"({"mode":"image","until":"2026-12-12T18:00:00+01:00","comfy":"running","queue":2,"by":"bot"})");
    REQUIRE(image.has_value());
    CHECK(image->mode == "image");
    CHECK(image->until == at(1797094800));
    CHECK(image->comfy == "running");
    CHECK(image->queue == 2);
    CHECK(image->by == "bot");
    CHECK(describe_gpu(*image).contains("turned on from Discord"));

    const auto normal =
        read_gpu_status("starting...\n{\"mode\":\"normal\",\"until\":null,\"comfy\":\"stopped\",\"queue\":0,\"by\":null}\n");
    REQUIRE(normal.has_value());
    CHECK(normal->mode == "normal");
    CHECK_FALSE(normal->until.has_value());
    CHECK(normal->by.empty());

    CHECK_FALSE(read_gpu_status("nothing").has_value());
    CHECK_FALSE(read_gpu_status(R"({"comfy":"running"})").has_value());
}

TEST_CASE("each exit code means what bot_gpu.ps1 says it does", "[imagegen]") {
    const auto done =
        read_gpu_outcome({.exit_code = 0, .output = R"({"mode":"normal","comfy":"stopped","queue":0})", .errors = "", .timed_out = false});
    CHECK(done.what == gpu_outcome::kind::done);
    REQUIRE(done.status.has_value());

    CHECK(read_gpu_outcome({.exit_code = 0, .output = "garbled", .errors = "", .timed_out = false}).what == gpu_outcome::kind::failed);
    CHECK(read_gpu_outcome({.exit_code = 2, .output = "", .errors = "refused", .timed_out = false}).what == gpu_outcome::kind::refused);
    CHECK(read_gpu_outcome({.exit_code = 3, .output = "", .errors = "queue not empty", .timed_out = false}).what ==
          gpu_outcome::kind::busy);
    CHECK(read_gpu_outcome({.exit_code = 1, .output = "", .errors = "boom", .timed_out = false}).detail == "boom");
    CHECK(read_gpu_outcome({.exit_code = -1, .output = "", .errors = "", .timed_out = true}).what == gpu_outcome::kind::timed_out);

    const auto owner =
        read_gpu_outcome({.exit_code = 4, .output = "", .errors = "owner window until 2026-12-12T18:00:00+01:00\n", .timed_out = false});
    CHECK(owner.what == gpu_outcome::kind::owner_window);
    CHECK(describe_gpu_problem(owner) == "the owner turned image mode on themselves, until <t:1797094800:t>; only they can end it early");

    // ssh's own failure, before the script ran at all.
    const auto unreachable = read_gpu_outcome(
        {.exit_code = 255, .output = "", .errors = "ssh: connect to host 192.168.1.10 port 22: No route to host", .timed_out = false});
    CHECK(unreachable.what == gpu_outcome::kind::unreachable);
    CHECK(describe_gpu_problem(unreachable).starts_with("i can't reach the laptop: ssh: connect"));

    CHECK(gpu_action_on(5) == "on 5");
}
