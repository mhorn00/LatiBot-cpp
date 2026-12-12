#include "control.hpp"

#include "core/util/text.hpp"

#include <format>

namespace latibot::minecraft {

auto to_string(control_action action) -> std::string_view {
    switch (action) {
    case control_action::start:
        return "start";
    case control_action::stop:
        return "stop";
    case control_action::restart:
        return "restart";
    case control_action::status:
        return "status";
    }
    return "status";
}

auto control_program(const std::vector<std::string>& words, control_action action) -> std::optional<util::program> {
    return util::configured_program(words, "{action}", to_string(action));
}

auto control_outcome(const util::run_result& ran) -> std::expected<std::string, std::string> {
    if (ran.timed_out) return std::unexpected(std::string("it took too long, so i stopped waiting"));
    if (ran.exit_code == 0) return std::string(util::trim(ran.output));
    const std::string_view said = util::trim(ran.errors).empty() ? util::trim(ran.output) : util::trim(ran.errors);
    if (said.empty()) return std::unexpected(std::format("it failed (exit {})", ran.exit_code));
    return std::unexpected(std::format("it failed (exit {}): {}", ran.exit_code, util::truncate(said, 300)));
}

auto unit_state(std::string_view output) -> std::string {
    const std::string_view trimmed = util::trim(output);
    return std::string(trimmed.substr(0, trimmed.find_first_of(" \t\r\n")));
}

} // namespace latibot::minecraft
