// The command that starts, stops and restarts the server
// (src/modules/minecraft/docs/Minecraft.md §5.4).

#include "control.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace latibot::minecraft;

namespace {

/// The command main uses, from <bot-container>.
constexpr std::string_view main_command =
    "/usr/bin/ssh -i /path/to/bot/.ssh/minecraft_control -o BatchMode=yes -o StrictHostKeyChecking=yes "
    "-o UserKnownHostsFile=/path/to/bot/.ssh/known_hosts mc-control@192.0.2.54 {action} main";

} // namespace

TEST_CASE("the configured command is split into words, never through a shell", "[minecraft]") {
    CHECK(split_command("").empty());
    CHECK(split_command("   ").empty());
    CHECK(split_command("  a\tb   c ") == std::vector<std::string>{"a", "b", "c"});
    CHECK(split_command(main_command).size() == 12);
}

TEST_CASE("each action goes where {action} is", "[minecraft]") {
    const std::vector<std::string> words = split_command(main_command);
    for (const control_action action : {control_action::start, control_action::stop, control_action::restart, control_action::status}) {
        const auto program = control_program(words, action);
        REQUIRE(program.has_value());
        CHECK(program->path == "/usr/bin/ssh");
        REQUIRE(program->arguments.size() == 11);
        CHECK(program->arguments[9] == to_string(action));
        CHECK(program->arguments[10] == "main");
    }
    CHECK_FALSE(control_program({}, control_action::start).has_value());
}

TEST_CASE("what running it said: its output, or why it failed", "[minecraft]") {
    CHECK(control_outcome({.exit_code = 0, .output = "active\n", .errors = "", .timed_out = false}) == "active");

    const auto refused = control_outcome({.exit_code = 2, .output = "", .errors = "mc-remote: unknown action\n", .timed_out = false});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == "it failed (exit 2): mc-remote: unknown action");

    const auto silent = control_outcome({.exit_code = 1, .output = "", .errors = "", .timed_out = false});
    CHECK(silent.error() == "it failed (exit 1)");

    CHECK_FALSE(control_outcome({.exit_code = -1, .output = "", .errors = "", .timed_out = true}).has_value());
}

TEST_CASE("status says the unit's state in its first word, whatever its exit code", "[minecraft]") {
    CHECK(unit_state("active\n") == "active");
    CHECK(unit_state("  inactive  ") == "inactive");
    CHECK(unit_state("failed (Result: exit-code)") == "failed");
    CHECK(unit_state("").empty());
}
