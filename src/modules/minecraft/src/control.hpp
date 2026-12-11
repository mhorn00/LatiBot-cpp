#pragma once

#include "core/util/process.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::minecraft {

/// What the control command is asked to do to the server
/// (src/modules/minecraft/docs/Minecraft.md §5.4).
enum class control_action : std::uint8_t { start, stop, restart, status };

[[nodiscard]] auto to_string(control_action action) -> std::string_view;

/// The configured command, split into words: the program, then its
/// arguments, one of which holds `{action}`. Empty when nothing is configured.
[[nodiscard]] auto split_command(std::string_view configured) -> std::vector<std::string>;

/// The program to run for `action`: every `{action}` replaced. The program
/// is found on PATH unless it is a path. Nothing when `words` is empty.
[[nodiscard]] auto control_program(const std::vector<std::string>& words, control_action action) -> std::optional<util::program>;

/// What running it said: its output when it worked, or why it didn't.
[[nodiscard]] auto control_outcome(const util::run_result& ran) -> std::expected<std::string, std::string>;

/// The unit's state from `status`'s output: its first word, as systemd says
/// it ("active", "inactive", "activating", "failed").
[[nodiscard]] auto unit_state(std::string_view output) -> std::string;

} // namespace latibot::minecraft
