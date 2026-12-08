#include "links/replacement_format.hpp"

#include "core/util/text.hpp"
#include "core/util/url_scan.hpp"

#include <algorithm>
#include <array>
#include <format>

namespace latibot::events {
namespace {

constexpr std::string_view spoiler_bars = "||";

/// Links the checks render a format with: any two links will do, as long as
/// they are not alike, so the read-back can tell them apart.
constexpr std::string_view sample_url = "https://mirror.example/somebody/status/1";
constexpr std::string_view other_sample_url = "https://other.example/someone/video/2";

auto is_space(char letter) -> bool {
    return letter == ' ' || letter == '\t' || letter == '\r' || letter == '\n';
}

auto trim_start(std::string_view text) -> std::string_view {
    while (!text.empty() && is_space(text.front()))
        text.remove_prefix(1);
    return text;
}

auto trim_end(std::string_view text) -> std::string_view {
    while (!text.empty() && is_space(text.back()))
        text.remove_suffix(1);
    return text;
}

/// `part` of a format with its `{spoiler}`s filled in.
auto expand(std::string_view part, bool spoilered) -> std::string {
    std::string out;
    for (std::size_t at = 0; at < part.size();) {
        if (part.substr(at).starts_with(spoiler_placeholder)) {
            if (spoilered) out += spoiler_bars;
            at += spoiler_placeholder.size();
        } else {
            out.push_back(part[at++]);
        }
    }
    return out;
}

/// What comes before the link on a line in `format`, and what after.
struct line_frame {
    std::string before;
    std::string after;
};

auto frame(std::string_view format, bool spoilered) -> line_frame {
    const std::size_t at = format.find(url_placeholder);
    if (at == std::string_view::npos) return {.before = expand(format, spoilered), .after = {}};

    line_frame parts{.before = expand(format.substr(0, at), spoilered),
                     .after = expand(format.substr(at + url_placeholder.size()), spoilered)};
    // A format with no {spoiler} of its own spoilers the whole line.
    if (spoilered && !format.contains(spoiler_placeholder)) {
        parts.before.insert(0, spoiler_bars);
        parts.after += spoiler_bars;
    }
    return parts;
}

/// The link on one line in `format`, or nothing when the line is not one.
auto match_line(std::string_view format, std::string_view line) -> std::optional<std::string> {
    for (const bool spoilered : {false, true}) {
        const line_frame parts = frame(format, spoilered);

        // Discord trims a message, so the first line may have lost what the
        // format starts with and the last what it ends with: spaces only.
        const std::string_view before = trim_start(parts.before);
        const std::string_view after = trim_end(parts.after);
        const std::string_view text = trim_end(trim_start(line));

        if (text.size() <= before.size() + after.size() || !text.starts_with(before) || !text.ends_with(after)) continue;
        const std::string_view link = text.substr(before.size(), text.size() - before.size() - after.size());

        // The middle has to be one whole link, and nothing else.
        if (std::ranges::any_of(link, is_space)) continue;
        const std::vector<util::found_link> found = util::find_links(link);
        if (found.size() != 1 || found.front().begin != 0 || found.front().end != link.size()) continue;
        return std::string(link);
    }
    return std::nullopt;
}

/// The first `{name}` in `format` that is neither `{url}` nor `{spoiler}`.
auto unknown_placeholder(std::string_view format) -> std::optional<std::string_view> {
    for (std::size_t open = format.find('{'); open != std::string_view::npos; open = format.find('{', open + 1)) {
        const std::size_t close = format.find('}', open);
        if (close == std::string_view::npos) return std::nullopt;

        const std::string_view token = format.substr(open, close - open + 1);
        const std::string_view name = token.substr(1, token.size() - 2);
        const bool word = !name.empty() && std::ranges::all_of(name, [](char letter) {
            return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || letter == '_';
        });
        if (word && token != url_placeholder && token != spoiler_placeholder) return token;
    }
    return std::nullopt;
}

} // namespace

auto render_replacement_line(std::string_view format, std::string_view url, bool spoilered) -> std::string {
    const line_frame parts = frame(format, spoilered);
    return parts.before + std::string(url) + parts.after;
}

auto match_replacement_format(std::string_view format, std::string_view content) -> std::optional<std::vector<std::string>> {
    if (!format.contains(url_placeholder)) return std::nullopt;

    std::vector<std::string> urls;
    for (const std::string_view line : util::lines(util::trim(content))) {
        auto link = match_line(format, line);
        if (!link) return std::nullopt;
        urls.push_back(std::move(*link));
    }
    if (urls.empty()) return std::nullopt;
    return urls;
}

auto distinctive_format(std::string_view format) -> bool {
    std::string rest(format);
    for (const std::string_view placeholder : {url_placeholder, spoiler_placeholder}) {
        for (std::size_t at = rest.find(placeholder); at != std::string::npos; at = rest.find(placeholder)) {
            rest.erase(at, placeholder.size());
        }
    }
    return std::ranges::any_of(rest, [](char letter) { return !is_space(letter) && letter != '|'; });
}

auto check_replacement_format(std::string_view text) -> std::optional<std::string> {
    const std::string_view format = util::trim(text);

    if (format.contains('\n') || format.contains('\r')) {
        return std::string("a format is one line, for one link; each link of a replacement gets a line of its own");
    }
    if (const std::size_t length = util::character_count(format); length > max_replacement_format_length) {
        return std::format("that's {} characters; {} is the most a format takes", length, max_replacement_format_length);
    }

    const std::size_t urls = util::count_occurrences(format, url_placeholder);
    if (urls == 0) return std::string("a format needs {url}, where the link goes");
    if (urls > 1) return std::string("{url} can only be in a format once");

    const std::size_t spoilers = util::count_occurrences(format, spoiler_placeholder);
    if (spoilers != 0 && spoilers != 2) {
        return std::string("{spoiler} goes in twice, before and after what gets spoilered, or not at all");
    }
    if (const auto unknown = unknown_placeholder(format)) {
        return std::format("{} isn't something i can fill in; a format has {{url}}, and {{spoiler}} if you like", *unknown);
    }

    // Each way a line can come out, read as Discord reads it.
    for (const bool spoilered : {false, true}) {
        const std::string line = render_replacement_line(format, sample_url, spoilered);
        const std::vector<util::found_link> found = util::find_links(line);
        if (found.size() > 1) return std::string("a format can't have a link of its own besides {url}");
        if (found.empty() || found.front().url != sample_url) {
            return std::string("the link runs into the text around it; put a space or a bracket right after {url}");
        }
        if (found.front().in_code) return std::string("the link would be inside code, where Discord never previews it");
        if (found.front().embed_suppressed) return std::string("<…> around the link turns its preview off");
    }

    // And read back, as a recompute would, or link stats could not count
    // replacements in it later.
    const std::string sample =
        std::format("{}\n{}", render_replacement_line(format, sample_url, false), render_replacement_line(format, other_sample_url, true));
    const auto read_back = match_replacement_format(format, sample);
    if (!read_back || *read_back != std::vector<std::string>{std::string(sample_url), std::string(other_sample_url)}) {
        return std::string("the bot couldn't tell its own replacements in that format apart later, so link stats couldn't count them");
    }
    return std::nullopt;
}

} // namespace latibot::events
