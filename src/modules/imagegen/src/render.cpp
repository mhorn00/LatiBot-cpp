#include "render.hpp"

#include "core/ui/paginator.hpp"
#include "core/util/text.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace latibot::imagegen {
namespace {

constexpr std::size_t message_limit = 2000;
/// How much of a prompt the result shows; the rest of the message is short.
constexpr std::size_t prompt_shown = 1500;
/// How much of a prompt a gallery line shows.
constexpr std::size_t gallery_prompt = 90;

auto discord_time(std::chrono::sys_seconds when, char style) -> std::string {
    return std::format("<t:{}:{}>", when.time_since_epoch().count(), style);
}

/// The prompt as somebody else's words: quoted, and plain, so markdown in it
/// does nothing.
auto quoted(std::string_view text, std::size_t limit) -> std::string {
    // Named: the lines point into it, and a temporary would be gone before
    // the loop read them.
    const std::string cut = util::truncate(util::trim(text), limit);
    std::string out;
    for (const std::string_view line : util::lines(cut)) {
        out += "> ";
        out += util::plain_text(line);
        out.push_back('\n');
    }
    return out;
}

auto encoded_id(std::string_view view, std::string_view argument) -> std::string {
    return ui::encode({.view = std::string(view), .page = 0, .argument = std::string(argument)}).value_or(std::string(view));
}

} // namespace

auto model_label(std::span<const model_info> models, std::string_view id) -> std::string {
    const auto found = std::ranges::find(models, id, &model_info::id);
    return found == models.end() ? std::string(id) : found->label;
}

auto find_model(std::span<const model_info> models, std::string_view typed) -> const model_info* {
    const std::string_view wanted = util::trim(typed);
    for (const model_info& model : models) {
        if (util::equals_ignoring_case(model.id, wanted) || util::equals_ignoring_case(model.label, wanted)) return &model;
    }
    return nullptr;
}

auto describe_progress(std::string_view state, int queue_position, int percent) -> std::string {
    if (state == submitting) return "sending it to the laptop…";
    if (state == "filtering") return "checking the prompt…";
    if (state == "queued") {
        return queue_position > 0 ? std::format("waiting its turn: {} ahead of it…", queue_position) : std::string("next up…");
    }
    if (state == "running") return percent > 0 ? std::format("making it: {}%", percent) : std::string("making it…");
    return "working on it…";
}

auto progress_message(const image_job& job, std::string_view model, std::string_view progress) -> dpp::message {
    dpp::message shown(std::format("{}-# {} · {} · {}", quoted(job.prompt, 300), model, job.shape, progress));
    shown.set_allowed_mentions();
    dpp::component row;
    row.add_component(button(cancel_view, std::to_string(job.id), "Cancel", dpp::cos_secondary));
    shown.add_component(row);
    return shown;
}

auto result_text(const image_job& job, std::string_view model, bool adjusted) -> std::string {
    std::string text = quoted(job.prompt, prompt_shown);
    text += std::format("-# {} · {}", model, job.shape);
    if (!job.seed.empty()) text += std::format(" · seed {}", job.seed);
    text += std::format(" · by <@{}>", job.user_id.str());
    if (adjusted) text += "\n-# the filter adjusted this prompt before making it";
    return util::truncate(text, message_limit);
}

auto describe_job_error(std::string_view code) -> std::string {
    if (code == "blocked_prompt") return "the filter blocked that prompt, so nothing was made";
    if (code == "cancelled") return "cancelled";
    if (code == "oom") return "the laptop ran out of GPU memory making it; it doesn't count against your limit, so try again";
    if (code == "restarted") return "ComfyUI restarted before it was made; it doesn't count against your limit, so try again";
    if (code == "timeout") return "it took too long, so the laptop gave up; it doesn't count against your limit";
    if (code == "lost") return "the laptop lost track of it; it doesn't count against your limit";
    return "something went wrong on the laptop; it doesn't count against your limit";
}

auto describe_failure(const api_failure& failure) -> std::string {
    switch (failure.what) {
    case api_failure::kind::offline:
        return std::string(offline_text);
    case api_failure::kind::bad_reply:
        return "the laptop answered with something i don't understand; it's in the log";
    case api_failure::kind::refused:
        break;
    }
    if (failure.code == "busy") {
        return failure.retry_after_seconds && *failure.retry_after_seconds > 0
                   ? std::format("the laptop is busy; try again in about {} seconds", *failure.retry_after_seconds)
                   : std::string("the laptop is busy; try again in a bit");
    }
    if (failure.code == "blocked_prompt") return "the filter blocked that prompt, so nothing was made";
    if (failure.code == "unknown_model") return "the laptop doesn't have that model any more; pick another";
    if (failure.code == "nsfw_disabled") {
        return failure.message.empty()
                   ? std::string("NSFW mode is off on the laptop")
                   : std::format("the laptop refused NSFW mode: {}", util::plain_text(util::truncate(failure.message, 300)));
    }
    if (failure.code == "unauthorized") return "the laptop didn't accept my token; an admin needs to check it";
    if (failure.code == "bad_request" && !failure.supported_shapes.empty()) {
        std::string shapes;
        for (const std::string& each : failure.supported_shapes) {
            if (!shapes.empty()) shapes += ", ";
            shapes += each;
        }
        return std::format("that model only makes {}", shapes);
    }
    if (!failure.message.empty()) return std::format("the laptop refused: {}", util::plain_text(util::truncate(failure.message, 300)));
    return "the laptop refused that";
}

auto describe_over_cap(const over_cap& over) -> std::string {
    if (over.window == "at once") {
        return std::format("you already have {} being made; wait for {} to finish", over.limit, over.limit == 1 ? "it" : "one");
    }
    std::string said =
        std::format("that's your {} for the {} here", over.limit == 1 ? "one image" : std::format("{} images", over.limit), over.window);
    if (over.free_at) said += std::format("; you can ask again {}", discord_time(*over.free_at, 'R'));
    return said;
}

auto describe_caps(const caps& limits) -> std::string {
    const auto one = [](std::optional<int> limit, std::string_view window) {
        return limit ? std::format("{} {}", *limit, window) : std::format("no limit {}", window);
    };
    return std::format("{}, {}, {}; {} at once", one(limits.per_minute, "a minute"), one(limits.per_hour, "an hour"),
                       one(limits.per_day, "a day"), limits.at_once ? std::to_string(*limits.at_once) : std::string("any number"));
}

auto message_link(dpp::snowflake guild_id, dpp::snowflake channel_id, dpp::snowflake message_id) -> std::string {
    return std::format("https://discord.com/channels/{}/{}/{}", guild_id.str(), channel_id.str(), message_id.str());
}

auto render_gallery(std::span<const image_job> jobs, std::span<const model_info> models, std::optional<dpp::snowflake> person, int page)
    -> dpp::message {
    const int current = ui::clamp_page(page, jobs.size(), gallery_per_page);
    const ui::page_range window = ui::range_for(current, jobs.size(), gallery_per_page);

    std::string heading = person ? std::format("**Images by <@{}>**\n", person->str()) : std::string("**Images made here**\n");
    std::string body;
    if (jobs.empty()) {
        body = person ? "\nNone yet." : "\nNone yet. Anybody can make one with `/imagine`.";
    } else {
        std::vector<std::string> lines;
        for (std::size_t index = window.begin; index < window.end; ++index) {
            const image_job& job = jobs[index];
            const std::vector<std::string_view> prompt_lines = util::lines(util::trim(job.prompt));
            const std::string_view first = prompt_lines.empty() ? std::string_view{} : prompt_lines.front();
            std::string line =
                std::format("`#{}` {}{}", job.id, is_nsfw(job) ? "🔞 " : "", util::plain_text(util::truncate(first, gallery_prompt)));
            line += std::format(" — {}, <@{}> {}", model_label(models, job.model), job.user_id.str(), discord_time(job.created_at, 'd'));
            if (!job.reply_message_id.empty())
                line += std::format(" [view]({})", message_link(job.guild_id, job.channel_id, job.reply_message_id));
            lines.push_back(std::move(line));
        }
        const std::string footer = std::format("\n-# {}", ui::page_label(current, jobs.size(), gallery_per_page));
        body = util::fit_lines(lines, message_limit - heading.size() - footer.size() - 20) + footer;
    }

    dpp::message shown(heading + body);
    shown.set_allowed_mentions();
    const auto row = ui::controls({.view = std::string(gallery_view), .page = current, .argument = person ? person->str() : std::string{}},
                                  jobs.size(), gallery_per_page);
    if (row) shown.add_component(*row);
    return shown;
}

auto button(std::string_view view, std::string_view argument, std::string_view label, dpp::component_style style) -> dpp::component {
    return dpp::component().set_type(dpp::cot_button).set_style(style).set_label(std::string(label)).set_id(encoded_id(view, argument));
}

namespace {

auto note_text(const image_job& job, std::string_view model) -> std::string {
    std::string text =
        is_nsfw(job)
            ? std::format("An NSFW image <@{}> asked for in <#{}> was held: the output check thinks it may show a minor.\n",
                          job.user_id.str(), job.channel_id.str())
            : std::format("An image <@{}> asked for in <#{}> was held by the output check.\n", job.user_id.str(), job.channel_id.str());
    text += quoted(job.prompt, 600);
    text += std::format("-# {} · {}", model, job.shape);
    if (!job.final_prompt.empty()) {
        text += std::format("\n-# as made: ||{}||", util::plain_text(util::truncate(job.final_prompt, 600)));
    }
    return text;
}

} // namespace

auto held_note(const image_job& job, std::string_view model) -> dpp::message {
    // An NSFW hold is never sent over Discord, and only released after a
    // person has looked at it on the laptop (§3).
    dpp::message note(util::truncate(
        note_text(job, model) + (is_nsfw(job) ? "\nThe image isn't sent here. Look at it on the laptop's /t2i/bot page, and release it "
                                                "from there if it's fine; Discard throws it away."
                                              : "\nRelease posts it where it was asked for; Discard throws it away."),
        message_limit));
    note.set_allowed_mentions();
    dpp::component row;
    if (!is_nsfw(job)) row.add_component(button(release_view, std::to_string(job.id), "Release", dpp::cos_success));
    row.add_component(button(discard_view, std::to_string(job.id), "Discard", dpp::cos_danger));
    note.add_component(row);
    return note;
}

auto answered_note(const image_job& job, std::string_view model, std::string_view outcome) -> dpp::message {
    dpp::message note(util::truncate(std::format("{}\n**{}**", note_text(job, model), outcome), message_limit));
    note.set_allowed_mentions();
    return note;
}

auto ask_note(dpp::snowflake user, std::string_view server, dpp::snowflake channel, int hours) -> dpp::message {
    dpp::message note(
        std::format("<@{}> asked in **{}** (<#{}>) for image gen to be turned on.", user.str(), util::plain_text(server), channel.str()));
    note.set_allowed_mentions();
    dpp::component row;
    row.add_component(button(enable_view, std::to_string(hours), std::format("Turn it on for {} h", hours), dpp::cos_success));
    note.add_component(row);
    return note;
}

} // namespace latibot::imagegen
