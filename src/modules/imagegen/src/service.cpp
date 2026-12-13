#include "service.hpp"

#include "render.hpp"

#include "core/ports/clock.hpp"
#include "core/ports/discord_gateway.hpp"
#include "core/util/log.hpp"
#include "core/util/text.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace latibot::imagegen {
namespace {

using namespace std::chrono_literals;

/// How long a list of models is good for.
constexpr auto models_good_for = 5min;
/// How long after a failed look before the next.
constexpr auto models_retry_after = 30s;
/// The longest wait between two looks at a job while the laptop is off.
constexpr std::chrono::seconds longest_poll{60};
/// How long a job is followed through the laptop being off before it is
/// given up on.
constexpr auto give_up_after = 24h;
/// How long the owner may release a held image from the laptop's gallery.
constexpr auto held_for = std::chrono::days(7);
/// How long the switch may take: turning image mode on starts ComfyUI.
constexpr std::chrono::seconds gpu_timeout{180};
/// How long somebody waits to ask the admins again, and a server too.
constexpr auto ask_again_after = 30min;
/// How long before the reply's token runs out it says where the image will go.
constexpr auto closing_time = 1min;

/// The file name and type `bytes` are, by their first bytes.
auto image_file(std::string_view bytes, std::string_view stem) -> std::pair<std::string, std::string> {
    if (bytes.starts_with("RIFF") && bytes.size() > 12 && bytes.substr(8, 4) == "WEBP") {
        return {std::format("{}.webp", stem), "image/webp"};
    }
    if (bytes.starts_with("\xFF\xD8")) return {std::format("{}.jpg", stem), "image/jpeg"};
    return {std::format("{}.png", stem), "image/png"};
}

/// A result's file name without its extension: spoilered when it was made in
/// NSFW mode.
auto file_stem(const image_job& job) -> std::string {
    return std::format("{}image-{}", is_nsfw(job) ? "SPOILER_" : "", job.id);
}

auto joined(const std::vector<std::string>& words) -> std::string {
    std::string out;
    for (const std::string& each : words) {
        if (!out.empty()) out += ",";
        out += each;
    }
    return out;
}

/// The job as the laptop says it now.
auto apply(image_job& job, const job_status& status) -> void {
    job.state = std::string(to_string(status.state));
    job.error = status.error;
    if (!status.final_prompt.empty()) job.final_prompt = status.final_prompt;
    if (!status.loras_added.empty()) job.loras = joined(status.loras_added);
    if (!status.seed.empty()) job.seed = status.seed;
    // The laptop's word on NSFW mode wins over ours, never the other way.
    if (status.mode == "nsfw") job.mode = "nsfw";
    if (!status.image_id.empty()) job.image_id = status.image_id;
}

/// A post in the job's channel, answering its /imagine reply when there
/// is one, which pings whoever asked and nobody else.
auto channel_post(const image_job& job, std::string content) -> dpp::message {
    dpp::message post(job.channel_id, util::truncate(content, 2000));
    if (!job.reply_message_id.empty()) post.set_reference(job.reply_message_id, job.guild_id, job.channel_id, false);
    post.set_allowed_mentions(false, false, false, false, {job.user_id}, {});
    return post;
}

auto plain(std::string text) -> dpp::message {
    dpp::message message(std::move(text));
    message.set_allowed_mentions();
    return message;
}

} // namespace

image_service::image_service(const imagegen_config& config, laptop_api& api, job_store& jobs, ports::discord_gateway& gateway,
                             ports::clock& clock)
    : config_(&config), api_(&api), jobs_(&jobs), gateway_(&gateway), clock_(&clock), gpu_words_(util::split_command(config.gpu_command)) {}

auto image_service::now() const -> std::chrono::sys_seconds {
    return std::chrono::floor<std::chrono::seconds>(clock_->now());
}

auto image_service::label(std::string_view model) const -> std::string {
    const std::scoped_lock lock(mutex_);
    return model_label(models_, model);
}

auto image_service::is_admin(dpp::snowflake user) const -> bool {
    return std::ranges::find(admins, user) != admins.end();
}

// --------------------------------------------------------------------------
// Models
// --------------------------------------------------------------------------

auto image_service::models() const -> std::vector<model_info> {
    const std::scoped_lock lock(mutex_);
    return models_;
}

auto image_service::models_stale() const -> bool {
    const std::scoped_lock lock(mutex_);
    return !models_at_ || clock_->steady_now() - *models_at_ > models_good_for;
}

auto image_service::refresh_models() -> dpp::task<api_result<std::vector<model_info>>> {
    auto listed = co_await api_->models();
    const std::scoped_lock lock(mutex_);
    refreshing_ = false;
    if (listed) {
        models_ = *listed;
        models_at_ = clock_->steady_now();
    } else {
        // Not for another half a minute, which a stale list's next look
        // waits for.
        models_at_ = clock_->steady_now() - models_good_for + models_retry_after;
    }
    co_return listed;
}

auto image_service::refresh_models_soon(const std::function<void(dpp::task<void>)>& detach) -> void {
    {
        const std::scoped_lock lock(mutex_);
        const bool stale = !models_at_ || clock_->steady_now() - *models_at_ > models_good_for;
        if (refreshing_ || !stale || !api_->configured()) return;
        refreshing_ = true;
    }
    detach([](image_service* service) -> dpp::task<void> { static_cast<void>(co_await service->refresh_models()); }(this));
}

// --------------------------------------------------------------------------
// Jobs
// --------------------------------------------------------------------------

auto image_service::submit(std::int64_t row, std::string user_name) -> dpp::task<submit_outcome> {
    std::optional<image_job> job = jobs_->find(row);
    if (!job) co_return submit_outcome{.taken = false, .reply = plain("that image went missing before i could send it"), .offline = false};

    generate_request request{
        .model = job->model,
        .prompt = job->prompt,
        .shape = job->shape,
        .seed = job->seed.empty() ? std::nullopt : std::optional<std::string>(job->seed),
        .mode = job->mode,
        .who = {.user_id = job->user_id, .user_name = std::move(user_name), .guild_id = job->guild_id, .channel_id = job->channel_id}};
    const api_result<accepted_job> accepted = co_await api_->generate(std::move(request));

    if (!accepted) {
        const api_failure& failure = accepted.error();
        if (failure.code == "blocked_prompt") {
            // It counts, as a blocked prompt always does: no probing the
            // filter for free.
            job->state = "failed";
            job->error = "blocked_prompt";
            job->counts = true;
            jobs_->update(*job, now());
        } else {
            jobs_->forget(row);
        }
        util::log().info("the laptop didn't take image {} from {} in guild {}: {} {}", row, job->user_id, job->guild_id,
                         failure.code.empty() ? "(no code)" : failure.code, failure.message);
        co_return submit_outcome{
            .taken = false, .reply = plain(describe_failure(failure)), .offline = failure.what == api_failure::kind::offline};
    }

    jobs_->taken(row, accepted->job_id, now());
    job->job_id = accepted->job_id;
    job->state = std::string(to_string(accepted->state));
    util::log().info("image {} is the laptop's job {}, for {} in guild {}", row, accepted->job_id, job->user_id, job->guild_id);
    co_return submit_outcome{.taken = true,
                             .reply = progress_message(*job, label(job->model), describe_progress(job->state, accepted->queue_position, 0)),
                             .offline = false};
}

auto image_service::show(const std::optional<live_reply>& reply, dpp::message message) -> dpp::task<bool> {
    if (!reply || clock_->steady_now() >= reply->until) co_return false;
    const auto edited = co_await gateway_->edit_interaction_response(reply->application_id, reply->token, std::move(message));
    if (!edited) {
        util::log().debug("couldn't edit an /imagine reply: {}", edited.error().message);
        co_return false;
    }
    co_return true;
}

auto image_service::follow(std::int64_t row, std::optional<live_reply> reply) -> dpp::task<void> {
    if (reply) {
        const std::scoped_lock lock(mutex_);
        std::erase_if(live_, [&](const auto& each) { return clock_->steady_now() >= each.second.until; });
        live_[row] = *reply;
    }

    std::string shown;
    bool told_where = false;
    int failures = 0;
    while (true) {
        std::chrono::seconds wait{config_->poll_seconds};
        for (int doubled = 0; doubled < failures && wait < longest_poll; ++doubled)
            wait *= 2;
        co_await sleep(std::min(wait, longest_poll));

        std::optional<image_job> job = jobs_->find(row);
        if (!job || job->job_id.empty()) co_return;

        const api_result<job_status> status = co_await api_->job(job->job_id);
        if (!status) {
            const api_failure& failure = status.error();
            const bool lost = failure.what == api_failure::kind::refused && failure.http_status == 404;
            if (!lost && now() - job->created_at < give_up_after) {
                ++failures;
                continue;
            }
            util::log().warn("giving up on image {}, the laptop's job {}: {}", row, job->job_id, failure.message);
            job->state = "failed";
            job->error = "lost";
            job->counts = false;
            jobs_->update(*job, now());
            job_status lost_status;
            lost_status.state = job_state::failed;
            lost_status.error = "lost";
            co_await deliver(*job, std::move(lost_status), reply);
            co_return;
        }
        failures = 0;

        apply(*job, *status);
        if (is_pending(status->state)) {
            jobs_->update(*job, now());
            if (reply && !told_where && clock_->steady_now() >= reply->until - closing_time) {
                // The reply can't be edited for much longer: say where the
                // image will go instead.
                told_where = co_await show(
                    reply, progress_message(*job, label(job->model), "still going; i'll post it in this channel when it's done"));
                shown = "told";
                continue;
            }
            const std::string progress = describe_progress(job->state, status->queue_position, status->percent);
            if (progress != shown && !told_where && co_await show(reply, progress_message(*job, label(job->model), progress))) {
                shown = progress;
            }
            continue;
        }

        co_await deliver(std::move(*job), *status, reply);
        co_return;
    }
}

auto image_service::fetch_image(const std::string& image_id) -> dpp::task<std::optional<std::pair<std::string, std::string>>> {
    if (image_id.empty()) co_return std::nullopt;
    // Named, since GCC 14 trips over a braced list in a coroutine.
    static constexpr std::array<std::string_view, 2> formats{"png", "webp"};
    for (const std::string_view format : formats) {
        auto bytes = co_await api_->image(image_id, format);
        if (!bytes) {
            util::log().warn("couldn't fetch image {} as {}: {}", image_id, format, bytes.error().message);
            if (bytes.error().what == api_failure::kind::offline) co_return std::nullopt;
            continue;
        }
        if (bytes->size() <= attachment_limit) co_return std::pair{std::move(*bytes), std::string(format)};
    }
    co_return std::nullopt;
}

auto image_service::deliver(image_job job, job_status status, std::optional<live_reply> reply) -> dpp::task<void> {
    switch (status.state) {
    case job_state::held:
        co_await deliver_held(std::move(job), reply);
        co_return;

    case job_state::done:
    case job_state::released: {
        job.counts = true;
        jobs_->update(job, now());
        util::log().info("image {} is made: {} for {} in guild {}, prompt as made: {}", job.id, job.model, job.user_id, job.guild_id,
                         job.final_prompt);

        const std::string text = result_text(job, label(job.model), !status.removed.empty());
        auto image = co_await fetch_image(job.image_id);
        dpp::message made = plain(image ? text : text + "\n-# it was made, but i couldn't fetch it from the laptop");
        if (image) {
            const auto [name, type] = image_file(image->first, file_stem(job));
            made.add_file(name, image->first, type);
        }
        if (co_await show(reply, made)) co_return;

        dpp::message post = channel_post(job, std::format("<@{}>, your image is ready:\n{}", job.user_id.str(), made.content));
        post.file_data = made.file_data;
        if (const auto sent = co_await gateway_->send_message(std::move(post)); !sent) {
            util::log().warn("couldn't post image {} in channel {}: {}", job.id, job.channel_id, sent.error().message);
        }
        co_return;
    }

    case job_state::failed:
    case job_state::discarded:
    default: {
        const std::string code = status.state == job_state::discarded ? std::string("discarded") : status.error;
        job.counts = code == "blocked_prompt";
        jobs_->update(job, now());
        util::log().info("image {} for {} in guild {} failed: {} {}", job.id, job.user_id, job.guild_id, code, status.message);

        const std::string text =
            code == "discarded" ? std::string("the output check held it, and it was discarded") : describe_job_error(code);
        if (co_await show(reply, plain(text))) co_return;
        if (code == "cancelled") co_return; // They know.
        const auto sent = co_await gateway_->send_message(
            channel_post(job, std::format("<@{}>, your image couldn't be made: {}", job.user_id.str(), text)));
        if (!sent) util::log().warn("couldn't say image {} failed in channel {}: {}", job.id, job.channel_id, sent.error().message);
        co_return;
    }
    }
}

auto image_service::deliver_held(image_job job, std::optional<live_reply> reply) -> dpp::task<void> {
    // Held doesn't count: the slot goes back.
    job.state = "held";
    job.counts = false;
    jobs_->update(job, now());
    util::log().info("image {} for {} in guild {} was held by the output check; prompt as made: {}", job.id, job.user_id, job.guild_id,
                     job.final_prompt);

    const std::string text =
        "the output check held this one, so it won't be posted unless an admin releases it. It doesn't count against your limit.";
    if (!co_await show(reply, plain(text))) {
        const auto sent = co_await gateway_->send_message(channel_post(job, std::format("<@{}>, {}", job.user_id.str(), text)));
        if (!sent) util::log().warn("couldn't say image {} was held in channel {}: {}", job.id, job.channel_id, sent.error().message);
    }

    if (!direct_message || admins.empty()) co_return;
    // An NSFW hold may show a minor: it is never fetched or sent over
    // Discord. The admins are told, and look at it on the laptop (§3).
    api_result<std::string> image = std::unexpected(api_failure{});
    if (!is_nsfw(job)) {
        image = co_await api_->held_image(job.job_id);
        if (!image) util::log().warn("couldn't fetch held image {} for the admins: {}", job.id, image.error().message);
    }
    const std::string model = label(job.model);
    for (const dpp::snowflake admin : admins) {
        dpp::message note = held_note(job, model);
        if (image) {
            const auto [name, type] = image_file(*image, std::format("SPOILER_held-{}", job.id));
            note.add_file(name, *image, type);
        }
        const auto sent = co_await direct_message(admin, std::move(note));
        if (!sent) {
            util::log().warn("couldn't tell {} image {} was held: {}", admin, job.id, sent.error().message);
            continue;
        }
        jobs_->add_note(job.id, sent->channel_id, sent->id);
    }
}

auto image_service::post_released(image_job job) -> dpp::task<bool> {
    job.state = "released";
    job.counts = true;
    jobs_->update(job, now());

    std::optional<std::pair<std::string, std::string>> image = co_await fetch_image(job.image_id);
    if (!image) {
        if (auto held = co_await api_->held_image(job.job_id); held && held->size() <= attachment_limit)
            image = std::pair<std::string, std::string>{*held, "png"};
    }
    if (!image) {
        util::log().warn("released image {} couldn't be fetched to post", job.id);
        co_return false;
    }

    const std::string text = result_text(job, label(job.model), false);
    const auto [name, type] = image_file(image->first, file_stem(job));

    std::optional<live_reply> reply;
    {
        const std::scoped_lock lock(mutex_);
        if (const auto found = live_.find(job.id); found != live_.end()) reply = found->second;
    }
    dpp::message made = plain(text);
    made.add_file(name, image->first, type);
    if (co_await show(reply, made)) co_return true;

    dpp::message post = channel_post(job, std::format("<@{}>, an admin released your image:\n{}", job.user_id.str(), text));
    post.add_file(name, image->first, type);
    const auto sent = co_await gateway_->send_message(std::move(post));
    if (!sent) util::log().warn("couldn't post released image {} in channel {}: {}", job.id, job.channel_id, sent.error().message);
    co_return sent.has_value();
}

auto image_service::answer_notes(const image_job& job, std::string_view outcome) -> dpp::task<void> {
    const dpp::message answered = answered_note(job, label(job.model), outcome);
    for (const auto& [channel, message] : jobs_->notes(job.id)) {
        dpp::message edit = answered;
        edit.channel_id = channel;
        edit.id = message;
        if (const auto edited = co_await gateway_->edit_message(std::move(edit)); !edited) {
            util::log().debug("couldn't update the note about held image {}: {}", job.id, edited.error().message);
        }
    }
}

auto image_service::release(std::int64_t row, dpp::snowflake by) -> dpp::task<std::string> {
    if (!is_admin(by)) co_return "only the bot's trusted users can release a held image";
    std::optional<image_job> job = jobs_->find(row);
    if (!job) co_return "that image is gone";
    if (job->state != "held") co_return std::format("it's {} already", job->state);
    if (is_nsfw(*job)) co_return "that one can only be released from the laptop's page, once somebody has looked at it there";

    const auto done = co_await api_->release(job->job_id);
    if (!done) co_return std::format("couldn't release it: {}", describe_failure(done.error()));
    // The laptop may only now say which image it is.
    if (const auto status = co_await api_->job(job->job_id); status) apply(*job, *status);

    util::log().info("held image {} released by {}", row, by);
    const bool posted = co_await post_released(*job);
    co_await answer_notes(*job, std::format("released by <@{}>", by.str()));
    co_return posted ? std::string("released, and posted") : std::string("released, but i couldn't post it; it's in the log");
}

auto image_service::discard(std::int64_t row, dpp::snowflake by) -> dpp::task<std::string> {
    if (!is_admin(by)) co_return "only the bot's trusted users can discard a held image";
    std::optional<image_job> job = jobs_->find(row);
    if (!job) co_return "that image is gone";
    if (job->state != "held") co_return std::format("it's {} already", job->state);

    const auto done = co_await api_->discard(job->job_id);
    if (!done) co_return std::format("couldn't discard it: {}", describe_failure(done.error()));

    job->state = "discarded";
    job->counts = false;
    jobs_->update(*job, now());
    util::log().info("held image {} discarded by {}", row, by);

    std::optional<live_reply> reply;
    {
        const std::scoped_lock lock(mutex_);
        if (const auto found = live_.find(row); found != live_.end()) reply = found->second;
    }
    static_cast<void>(co_await show(reply, plain("the output check held it, and it was discarded")));
    co_await answer_notes(*job, std::format("discarded by <@{}>", by.str()));
    co_return "discarded";
}

auto image_service::check_held() -> dpp::task<void> {
    for (image_job job : jobs_->held(now() - held_for)) {
        if (job.job_id.empty()) continue;
        const auto status = co_await api_->job(job.job_id);
        if (!status) {
            // Off, most likely: the next look will do.
            if (status.error().what == api_failure::kind::offline) co_return;
            continue;
        }
        if (status->state == job_state::released) {
            apply(job, *status);
            util::log().info("held image {} was released on the laptop", job.id);
            static_cast<void>(co_await post_released(job));
            co_await answer_notes(job, "released on the laptop");
        } else if (status->state == job_state::discarded) {
            job.state = "discarded";
            job.counts = false;
            jobs_->update(job, now());
            util::log().info("held image {} was discarded on the laptop", job.id);
            co_await answer_notes(job, "discarded on the laptop");
        }
    }
}

auto image_service::resume(const std::function<void(dpp::task<void>, std::string)>& detach) -> void {
    for (image_job job : jobs_->pending()) {
        if (job.job_id.empty()) {
            // The bot stopped between writing it down and the laptop taking
            // it: it never was.
            job.state = "failed";
            job.error = "lost";
            job.counts = false;
            jobs_->update(job, now());
            continue;
        }
        util::log().info("following image {}, the laptop's job {}, again", job.id, job.job_id);
        detach(follow(job.id, std::nullopt), std::format("following image {}", job.id));
    }
}

auto image_service::cancel(std::int64_t row, dpp::snowflake by, bool may_manage) -> dpp::task<std::string> {
    std::optional<image_job> job = jobs_->find(row);
    if (!job) co_return "that image is gone";
    if (job->user_id != by && !may_manage) co_return "only whoever asked for it can cancel it";
    if (job->state != submitting && !is_pending(parse_job_state(job->state))) co_return "it's already finished";
    if (job->job_id.empty()) co_return "it hasn't reached the laptop yet; try again in a moment";

    const auto done = co_await api_->cancel(job->job_id);
    if (!done) co_return std::format("couldn't cancel it: {}", describe_failure(done.error()));
    util::log().info("image {} cancelled by {}", row, by);
    co_return "cancelling it…";
}

// --------------------------------------------------------------------------
// The GPU
// --------------------------------------------------------------------------

auto image_service::gpu(std::string action) -> dpp::task<gpu_outcome> {
    const std::optional<util::program> program = util::configured_program(gpu_words_, "{action}", action);
    if (!program)
        co_return gpu_outcome{.what = gpu_outcome::kind::failed, .status = std::nullopt, .detail = "there's no gpu_command in my config"};
    util::log().info("running the GPU switch: {}", action);

    const auto runner = run_program;
    co_return co_await gpu_worker_.run<gpu_outcome>([to_run = *program, runner]() -> gpu_outcome {
        try {
            return read_gpu_outcome(runner ? runner(to_run) : util::run(to_run, gpu_timeout, std::size_t{64} << 10U));
        } catch (const util::process_error& error) {
            return {.what = gpu_outcome::kind::failed, .status = std::nullopt, .detail = error.what()};
        }
    });
}

auto image_service::may_ask(dpp::snowflake guild, dpp::snowflake user) -> bool {
    const std::scoped_lock lock(mutex_);
    const auto at = clock_->steady_now();
    const auto recent = [&](const std::map<dpp::snowflake, std::chrono::steady_clock::time_point>& asked, dpp::snowflake who) {
        const auto found = asked.find(who);
        return found != asked.end() && at - found->second < ask_again_after;
    };
    if (recent(asked_by_user_, user) || recent(asked_in_guild_, guild)) return false;
    asked_by_user_[user] = at;
    asked_in_guild_[guild] = at;
    return true;
}

} // namespace latibot::imagegen
