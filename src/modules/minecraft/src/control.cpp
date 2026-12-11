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

auto split_command(std::string_view configured) -> std::vector<std::string> {
    std::vector<std::string> words;
    std::size_t at = 0;
    while (at < configured.size()) {
        const std::size_t start = configured.find_first_not_of(" \t", at);
        if (start == std::string_view::npos) break;
        const std::size_t end = std::min(configured.find_first_of(" \t", start), configured.size());
        words.emplace_back(configured.substr(start, end - start));
        at = end;
    }
    return words;
}

auto control_program(const std::vector<std::string>& words, control_action action) -> std::optional<util::program> {
    if (words.empty()) return std::nullopt;

    constexpr std::string_view placeholder = "{action}";
    util::program made;
    const std::string& first = words.front();
    if (first.find_first_of("/\\") != std::string::npos) {
        made.path = first;
    } else {
        made.path = util::locate_program(first, {}).value_or(std::filesystem::path(first));
    }
    for (std::size_t at = 1; at < words.size(); ++at) {
        std::string argument = words[at];
        for (std::size_t found = argument.find(placeholder); found != std::string::npos; found = argument.find(placeholder)) {
            argument.replace(found, placeholder.size(), to_string(action));
        }
        made.arguments.push_back(std::move(argument));
    }
    return made;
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
