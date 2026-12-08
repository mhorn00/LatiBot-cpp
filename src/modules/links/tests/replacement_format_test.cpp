// The format a replacement is written in, per server
// (src/modules/links/docs/Url_Replacement.md §2.2).

#include "links/replacement_format.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <vector>

using latibot::events::check_replacement_format;
using latibot::events::default_replacement_format;
using latibot::events::distinctive_format;
using latibot::events::match_replacement_format;
using latibot::events::render_replacement_line;

namespace {

auto urls(std::initializer_list<const char*> each) -> std::optional<std::vector<std::string>> {
    return std::vector<std::string>(each.begin(), each.end());
}

auto refusal(std::string_view format) -> std::string {
    const auto problem = check_replacement_format(format);
    REQUIRE(problem.has_value());
    return *problem;
}

} // namespace

TEST_CASE("the default format is what the bot has always written", "[links]") {
    CHECK(render_replacement_line(default_replacement_format, "https://fxtwitter.com/a/status/1", false) ==
          "🔗 [_](https://fxtwitter.com/a/status/1)");
    CHECK(render_replacement_line(default_replacement_format, "https://fxtwitter.com/a/status/1", true) ==
          "🔗 ||[_](https://fxtwitter.com/a/status/1)||");
    CHECK_FALSE(check_replacement_format(default_replacement_format).has_value());
}

TEST_CASE("a format without {spoiler} spoilers the whole line", "[links]") {
    CHECK(render_replacement_line("-# [link]({url})", "https://a.example/1", false) == "-# [link](https://a.example/1)");
    CHECK(render_replacement_line("-# [link]({url})", "https://a.example/1", true) == "||-# [link](https://a.example/1)||");
}

TEST_CASE("{spoiler} goes where the format puts it", "[links]") {
    CHECK(render_replacement_line("{spoiler}🔗 {url}{spoiler}", "https://a.example/1", true) == "||🔗 https://a.example/1||");
    CHECK(render_replacement_line("{spoiler}🔗 {url}{spoiler}", "https://a.example/1", false) == "🔗 https://a.example/1");
}

TEST_CASE("a link that has {spoiler} in it is left as it is", "[links]") {
    CHECK(render_replacement_line("[_]({url})", "https://a.example/{spoiler}", true) == "||[_](https://a.example/{spoiler})||");
}

TEST_CASE("a format the bot cannot use is refused, with the reason", "[links]") {
    CHECK(refusal("").contains("{url}"));
    CHECK(refusal("🔗 [_](link)").contains("{url}"));
    CHECK(refusal("{url} {url}").contains("once"));
    CHECK(refusal("{spoiler}[_]({url})").contains("twice"));
    CHECK(refusal("{link} {url}").contains("{link}"));
    CHECK(refusal("🔗 {url}\n🔗").contains("one line"));
    CHECK(refusal(std::string(101, 'a') + "{url}").contains("characters"));

    // Nothing Discord would not preview.
    CHECK(refusal("`{url}`").contains("code"));
    CHECK(refusal("<{url}>").contains("preview off"));

    // Nothing a recompute could not read back.
    CHECK(refusal("{url} https://example.com/x").contains("link of its own"));
    CHECK(refusal("{url}abc").contains("runs into"));
}

TEST_CASE("a format is trimmed and otherwise taken as typed", "[links]") {
    CHECK_FALSE(check_replacement_format("  -# [↗]({url})  ").has_value());
    CHECK_FALSE(check_replacement_format("{url}").has_value());
    CHECK_FALSE(check_replacement_format("{spoiler}[_]({url}){spoiler} ← preview").has_value());
}

TEST_CASE("a message is read back in the format it was written in", "[links]") {
    const std::string format = "-# {spoiler}[↗]({url}){spoiler}";
    const std::string message = render_replacement_line(format, "https://fxtwitter.com/a/status/1", false) + "\n" +
                                render_replacement_line(format, "https://tfxktok.com/@a/video/2", true);
    CHECK(match_replacement_format(format, message) == urls({"https://fxtwitter.com/a/status/1", "https://tfxktok.com/@a/video/2"}));

    SECTION("not in another format") {
        CHECK_FALSE(match_replacement_format(default_replacement_format, message).has_value());
        CHECK_FALSE(match_replacement_format(format, "🔗 [_](https://fxtwitter.com/a/status/1)").has_value());
    }

    SECTION("not with anything else in it") {
        CHECK_FALSE(match_replacement_format(format, message + "\nlol").has_value());
        CHECK_FALSE(match_replacement_format(format, "-# [↗](https://fxtwitter.com/a/status/1 and more)").has_value());
        CHECK_FALSE(match_replacement_format(format, "").has_value());
    }

    SECTION("Discord trimming the message does not matter") {
        CHECK(match_replacement_format("{url} ", "https://a.example/1") == urls({"https://a.example/1"}));
    }
}

TEST_CASE("the default format reads back the bot's existing messages", "[links]") {
    CHECK(match_replacement_format(default_replacement_format,
                                   "🔗 [_](https://fxtwitter.com/a/status/1)\n🔗 ||[_](https://vxtwitter.com/b/status/2)||") ==
          urls({"https://fxtwitter.com/a/status/1", "https://vxtwitter.com/b/status/2"}));
}

TEST_CASE("a format with text of its own says a message is a replacement; the link alone does not", "[links]") {
    CHECK(distinctive_format(default_replacement_format));
    CHECK(distinctive_format("-# {url}"));
    CHECK_FALSE(distinctive_format("{url}"));
    CHECK_FALSE(distinctive_format("{spoiler}{url}{spoiler}"));
}
