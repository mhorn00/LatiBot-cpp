#include "gpu.hpp"

#include "core/util/text.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <format>

namespace latibot::imagegen {
namespace {

/// Exactly `width` digits at `at`, or nothing.
auto digits(std::string_view text, std::size_t at, std::size_t width) -> std::optional<int> {
    if (at + width > text.size()) return std::nullopt;
    int value = 0;
    const char* first = text.data() + at;
    const auto [stop, error] = std::from_chars(first, first + width, value);
    if (error != std::errc{} || stop != first + width) return std::nullopt;
    return value;
}

auto discord_time(std::chrono::sys_seconds when, char style) -> std::string {
    return std::format("<t:{}:{}>", when.time_since_epoch().count(), style);
}

} // namespace

auto read_iso_time(std::string_view text) -> std::optional<std::chrono::sys_seconds> {
    text = util::trim(text);
    // YYYY-MM-DDTHH:MM:SS
    if (text.size() < 19 || text[4] != '-' || text[7] != '-' || (text[10] != 'T' && text[10] != ' ') || text[13] != ':' ||
        text[16] != ':') {
        return std::nullopt;
    }
    const auto year = digits(text, 0, 4);
    const auto month = digits(text, 5, 2);
    const auto day = digits(text, 8, 2);
    const auto hour = digits(text, 11, 2);
    const auto minute = digits(text, 14, 2);
    const auto second = digits(text, 17, 2);
    if (!year || !month || !day || !hour || !minute || !second) return std::nullopt;

    const std::chrono::year_month_day date{std::chrono::year(*year), std::chrono::month(static_cast<unsigned>(*month)),
                                           std::chrono::day(static_cast<unsigned>(*day))};
    if (!date.ok() || *hour > 23 || *minute > 59 || *second > 60) return std::nullopt;

    std::size_t at = 19;
    if (at < text.size() && text[at] == '.') {
        ++at;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9')
            ++at;
    }

    std::chrono::seconds offset{0};
    if (at == text.size()) return std::nullopt; // No offset: not a moment.
    if (text[at] == 'Z' || text[at] == 'z') {
        if (at + 1 != text.size()) return std::nullopt;
    } else if (text[at] == '+' || text[at] == '-') {
        const auto offset_hours = digits(text, at + 1, 2);
        const bool colon = at + 3 < text.size() && text[at + 3] == ':';
        const auto offset_minutes = digits(text, at + (colon ? 4 : 3), 2);
        if (!offset_hours || !offset_minutes || at + (colon ? 6 : 5) != text.size()) return std::nullopt;
        offset = std::chrono::hours(*offset_hours) + std::chrono::minutes(*offset_minutes);
        if (text[at] == '-') offset = -offset;
    } else {
        return std::nullopt;
    }

    const std::chrono::sys_seconds local =
        std::chrono::sys_days(date) + std::chrono::hours(*hour) + std::chrono::minutes(*minute) + std::chrono::seconds(*second);
    return local - offset;
}

auto read_gpu_status(std::string_view line) -> std::optional<gpu_status> {
    // The last line that is an object: anything before it is noise.
    std::string_view chosen;
    for (const std::string_view each : util::lines(line)) {
        const std::string_view trimmed = util::trim(each);
        if (trimmed.starts_with('{')) chosen = trimmed;
    }
    if (chosen.empty()) return std::nullopt;

    const nlohmann::json body = nlohmann::json::parse(chosen, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return std::nullopt;

    const auto text = [&](std::string_view key) -> std::string {
        const auto found = body.find(key);
        return found != body.end() && found->is_string() ? found->get<std::string>() : std::string{};
    };

    gpu_status status{.mode = text("mode"), .until = std::nullopt, .comfy = text("comfy"), .queue = 0, .by = text("by")};
    if (status.mode.empty()) return std::nullopt;
    if (const std::string until = text("until"); !until.empty()) status.until = read_iso_time(until);
    if (const auto queue = body.find("queue"); queue != body.end() && queue->is_number_integer()) status.queue = queue->get<int>();
    return status;
}

auto read_gpu_outcome(const util::run_result& ran) -> gpu_outcome {
    const std::string detail(util::truncate(util::trim(util::trim(ran.errors).empty() ? ran.output : ran.errors), 300));
    if (ran.timed_out) return {.what = gpu_outcome::kind::timed_out, .status = std::nullopt, .detail = {}};
    switch (ran.exit_code) {
    case 0: {
        auto status = read_gpu_status(ran.output);
        if (!status) return {.what = gpu_outcome::kind::failed, .status = std::nullopt, .detail = "it said something i can't read"};
        return {.what = gpu_outcome::kind::done, .status = std::move(status), .detail = {}};
    }
    case 2:
        return {.what = gpu_outcome::kind::refused, .status = std::nullopt, .detail = detail};
    case 3:
        return {.what = gpu_outcome::kind::busy, .status = std::nullopt, .detail = detail};
    case 4:
        return {.what = gpu_outcome::kind::owner_window, .status = std::nullopt, .detail = detail};
    case 255:
        return {.what = gpu_outcome::kind::unreachable, .status = std::nullopt, .detail = detail};
    default:
        return {.what = gpu_outcome::kind::failed, .status = std::nullopt, .detail = detail};
    }
}

auto gpu_action_on(int hours) -> std::string {
    return std::format("on {}", hours);
}

auto describe_gpu(const gpu_status& status) -> std::string {
    std::string described;
    if (status.mode == "image") {
        described = "the GPU is making images";
        if (status.until) described += std::format(" until {} ({})", discord_time(*status.until, 't'), discord_time(*status.until, 'R'));
        if (status.by == "bot") {
            described += ", turned on from Discord";
        } else if (status.by == "owner") {
            described += ", turned on by the owner";
        }
    } else {
        described = "the GPU is with the language models, so image gen is off";
    }
    if (!status.comfy.empty()) described += std::format("; ComfyUI is {}", status.comfy);
    if (status.queue > 0) described += std::format(", {} in its queue", status.queue);
    return described;
}

auto describe_gpu_problem(const gpu_outcome& outcome) -> std::string {
    switch (outcome.what) {
    case gpu_outcome::kind::done:
        return {};
    case gpu_outcome::kind::refused:
        return "the laptop refused that command; its switch and mine may not match";
    case gpu_outcome::kind::busy:
        return "images are still being made, so i can't turn it off yet";
    case gpu_outcome::kind::owner_window: {
        // "owner window until <ISO>"
        const std::size_t at = outcome.detail.find("until ");
        if (at != std::string::npos) {
            if (const auto until = read_iso_time(outcome.detail.substr(at + 6))) {
                return std::format("the owner turned image mode on themselves, until {}; only they can end it early",
                                   discord_time(*until, 't'));
            }
        }
        return "the owner turned image mode on themselves; only they can end it early";
    }
    case gpu_outcome::kind::timed_out:
        return "the laptop took too long to answer, so i stopped waiting";
    case gpu_outcome::kind::unreachable:
        return outcome.detail.empty() ? std::string("i can't reach the laptop")
                                      : std::format("i can't reach the laptop: {}", outcome.detail);
    case gpu_outcome::kind::failed:
        break;
    }
    return outcome.detail.empty() ? std::string("the switch failed") : std::format("the switch failed: {}", outcome.detail);
}

} // namespace latibot::imagegen
