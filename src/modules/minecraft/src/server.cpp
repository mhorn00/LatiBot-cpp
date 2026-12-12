#include "server.hpp"

#include "core/config/bootstrap.hpp"
#include "core/config/guild_settings.hpp"
#include "core/events/message_pipeline.hpp"
#include "core/modules/host.hpp"
#include "core/ports/clock.hpp"
#include "core/ports/discord_gateway.hpp"
#include "core/ports/http_client.hpp"
#include "core/util/log.hpp"
#include "core/util/process.hpp"
#include "core/util/text.hpp"

#include <dpp/message.h>

#include <algorithm>
#include <format>
#include <utility>

namespace latibot::minecraft {
namespace {

/// How long a call waits for its answer.
constexpr std::chrono::seconds call_timeout{10};
/// How long the control command may take: stopping waits for the world to
/// save, up to two minutes.
constexpr std::chrono::seconds control_timeout{150};
constexpr std::chrono::seconds rcon_timeout{10};
/// How long contact may be lost, without the server saying it was stopping,
/// before the feed says so: long enough for a blip.
constexpr std::chrono::seconds lost_grace{60};
/// The least time between edits of the world-upgrade message.
constexpr std::chrono::seconds upgrade_edit_interval{5};
/// How long a watcher hears nothing more about the same player.
constexpr std::chrono::minutes watch_quiet{10};
/// How long a reply may be.
constexpr std::size_t reply_limit = 1900;

auto key_of(const player& who) -> std::string {
    return who.id.empty() ? "name:" + util::to_lower(who.name) : who.id;
}

/// A UUID as Mojang's API gives it, 32 hex digits, hyphenated.
auto hyphenate(std::string_view bare) -> std::string {
    if (bare.size() != 32) return util::to_lower(bare);
    return util::to_lower(
        std::format("{}-{}-{}-{}-{}", bare.substr(0, 8), bare.substr(8, 4), bare.substr(12, 4), bare.substr(16, 4), bare.substr(20)));
}

auto message_object(std::string_view literal) -> nlohmann::json {
    return {{"literal", literal}};
}

/// "2026-12-11T05:00:00Z", as the protocol takes an expiry.
auto iso_instant(std::chrono::sys_seconds when) -> std::string {
    return std::format("{:%FT%TZ}", when);
}

auto code_block(std::string_view text) -> std::string {
    std::string safe(text);
    for (std::size_t found = safe.find("```"); found != std::string::npos; found = safe.find("```", found + 1)) {
        safe.replace(found, 3, "`​``");
    }
    return std::format("```\n{}\n```", util::truncate(safe, reply_limit - 10));
}

} // namespace

minecraft_server::minecraft_server(modules::host& bot, minecraft_config config, std::string secret, std::string rcon_password,
                                   account_store& accounts, watch_store& watches)
    : bot_(&bot),
      config_(std::move(config)),
      secret_(std::move(secret)),
      rcon_password_(std::move(rcon_password)),
      rcon_(parse_endpoint(config_.rcon_address)),
      control_words_(util::split_command(config_.control_command)),
      accounts_(&accounts),
      watches_(&watches),
      rpc_(relay_, [this](std::string_view method, const nlohmann::json& params) { on_notification(method, params); }) {}

minecraft_server::~minecraft_server() {
    rpc_.fail_all(rpc_error{.what = rpc_error::kind::not_connected, .code = 0, .message = "the bot is stopping"});
}

// --------------------------------------------------------------------------
// The connection
// --------------------------------------------------------------------------

auto minecraft_server::use(rpc_transport* transport) -> void {
    relay_.target = transport;
}

auto minecraft_server::on_open() -> void {
    bool was_lost = false;
    {
        const std::scoped_lock lock(mutex_);
        connected_ = true;
        stopping_ = false;
        lost_at_.reset();
        was_lost = std::exchange(lost_announced_, false);
    }
    if (was_lost) announce(std::format("🟢 back in touch with **{}**", util::plain_text(config_.name)));
    bot_->detach(connected_work(), "reading the Minecraft server's state");
}

auto minecraft_server::on_closed() -> void {
    {
        const std::scoped_lock lock(mutex_);
        if (!connected_) return;
        connected_ = false;
        perf_.reset();
        world_.reset();
        if (!stopping_ && started_) lost_at_ = bot_->clock().steady_now();
        started_ = false;
    }
    rpc_.fail_all(rpc_error{.what = rpc_error::kind::not_connected, .code = 0, .message = "the connection closed"});
    mark_live_dirty();
}

auto minecraft_server::on_text(std::string_view text) -> void {
    rpc_.receive(text);
}

auto minecraft_server::sweep() -> void {
    const auto steady = bot_->clock().steady_now();
    rpc_.expire(steady);

    bool say_lost = false;
    {
        const std::scoped_lock lock(mutex_);
        if (lost_at_ && steady - *lost_at_ >= lost_grace && !connected_) {
            lost_at_.reset();
            lost_announced_ = true;
            say_lost = true;
        }
    }
    if (say_lost) announce(std::format("⚠️ lost touch with **{}**: it may have crashed", util::plain_text(config_.name)));
}

auto minecraft_server::refresh() -> dpp::task<void> {
    if (!connected()) {
        co_await update_live();
        co_return;
    }
    if (auto state = co_await call(methods::status); state.has_value()) handle(parse_status(*state));
    if (offers(methods::performance)) {
        auto read = co_await call(methods::performance);
        const std::scoped_lock lock(mutex_);
        perf_ = read.has_value() ? parse_performance(*read) : std::nullopt;
    }
    if (offers(methods::world)) {
        auto read = co_await call(methods::world);
        const std::scoped_lock lock(mutex_);
        world_ = read.has_value() ? parse_world(*read) : std::nullopt;
    }
    co_await update_live();
}

auto minecraft_server::connected() const -> bool {
    const std::scoped_lock lock(mutex_);
    return connected_;
}

auto minecraft_server::offers(std::string_view method) const -> bool {
    const std::scoped_lock lock(mutex_);
    return methods_.contains(std::string(method));
}

auto minecraft_server::call(std::string_view method, nlohmann::json params) -> dpp::task<rpc_result> {
    co_return co_await rpc_.call(method, std::move(params), bot_->clock().steady_now() + call_timeout);
}

auto minecraft_server::run_control(control_action action) -> dpp::task<std::expected<std::string, std::string>> {
    const std::optional<util::program> program = control_program(control_words_, action);
    if (!program) co_return std::unexpected(std::string("there's no control_command in my config"));
    util::log().info("running the Minecraft control command: {} {}", to_string(action), config_.name);
    co_return co_await control_worker_.run<std::expected<std::string, std::string>>(
        [program = *program]() -> std::expected<std::string, std::string> {
            try {
                return control_outcome(util::run(program, control_timeout, std::size_t{64} << 10U));
            } catch (const util::process_error& error) {
                return std::unexpected(std::format("couldn't run it: {}", error.what()));
            }
        });
}

auto minecraft_server::connected_work() -> dpp::task<void> {
    if (auto schema = co_await call(methods::discover); schema.has_value()) {
        const std::vector<std::string> names = discovered_methods(*schema);
        std::size_t lati_core = 0;
        {
            const std::scoped_lock lock(mutex_);
            methods_ = {names.begin(), names.end()};
            lati_core = static_cast<std::size_t>(
                std::ranges::count_if(methods_, [](const std::string& each) { return each.starts_with("lati-core:"); }));
        }
        const std::string version = (*schema).value("info", nlohmann::json::object()).value("version", std::string("?"));
        util::log().info("the Minecraft server offers {} methods and notifications (protocol {}), {} of them lati-core's", names.size(),
                         version, lati_core);
    } else {
        util::log().warn("couldn't ask the Minecraft server what it offers: {}", describe(schema.error()));
    }

    auto state = co_await call(methods::status);
    if (!state.has_value()) {
        util::log().warn("couldn't read the Minecraft server's state: {}", describe(state.error()));
        co_return;
    }
    handle(parse_status(*state));
    bool started = false;
    {
        const std::scoped_lock lock(mutex_);
        started = started_;
    }
    if (started) {
        static_cast<void>(co_await read_gamerules());
        co_await reconcile_allowlist();
    }
    co_await refresh();
}

auto minecraft_server::read_gamerules() -> dpp::task<bool> {
    auto rules = co_await call(methods::gamerules);
    if (!rules.has_value() || !rules->is_array()) co_return false;
    std::map<std::string, std::pair<std::string, nlohmann::json>> read;
    for (const nlohmann::json& each : *rules) {
        if (!each.is_object() || !each.contains("key")) continue;
        read[each.value("key", std::string())] = {each.value("type", std::string("integer")), each.value("value", nlohmann::json())};
    }
    const std::scoped_lock lock(mutex_);
    gamerules_ = std::move(read);
    co_return true;
}

auto minecraft_server::reconcile_allowlist() -> dpp::task<void> {
    const std::vector<linked_account> linked = accounts_->all();
    if (linked.empty()) co_return;
    auto listed = co_await call(methods::allowlist);
    if (!listed.has_value() || !listed->is_array()) {
        util::log().warn("couldn't read the Minecraft allowlist to add linked accounts to it");
        co_return;
    }
    std::set<std::string> on;
    for (const nlohmann::json& each : *listed) {
        if (const auto who = parse_player(each)) on.insert(who->id.empty() ? "name:" + util::to_lower(who->name) : who->id);
    }
    nlohmann::json missing = nlohmann::json::array();
    for (const linked_account& each : linked) {
        if (!on.contains(each.uuid)) missing.push_back(to_json(player{.id = each.uuid, .name = each.name}));
    }
    if (missing.empty()) co_return;
    const std::size_t count = missing.size();
    if (auto added = co_await call(methods::allowlist_add, nlohmann::json::array({std::move(missing)})); added.has_value()) {
        util::log().info("added {} linked Minecraft account(s) to the allowlist", count);
    } else {
        util::log().warn("couldn't add linked Minecraft accounts to the allowlist: {}", describe(added.error()));
    }
}

// --------------------------------------------------------------------------
// Events
// --------------------------------------------------------------------------

auto minecraft_server::on_notification(std::string_view method, const nlohmann::json& params) -> void {
    if (const auto event = decode_notification(method, params)) handle(*event);
}

auto minecraft_server::handle(const server_event& event) -> void {
    using namespace server_events;
    std::optional<std::chrono::seconds> session;

    if (const auto* state = std::get_if<server_events::status>(&event)) {
        const std::scoped_lock lock(mutex_);
        started_ = state->started;
        if (!state->version.empty()) version_ = state->version;
        std::map<std::string, online_player> now_on;
        for (const player& each : state->players) {
            const std::string key = key_of(each);
            const auto known = players_.find(key);
            now_on[key] = online_player{.who = each, .since = known != players_.end() ? known->second.since : std::nullopt};
        }
        players_ = std::move(now_on);
        return;
    }

    if (std::holds_alternative<started>(event)) {
        {
            const std::scoped_lock lock(mutex_);
            started_ = true;
            stopping_ = false;
        }
        bot_->detach(
            [](minecraft_server* self) -> dpp::task<void> {
                static_cast<void>(co_await self->read_gamerules());
                co_await self->reconcile_allowlist();
                co_await self->refresh();
            }(this),
            "reading the Minecraft server's state after it started");
    } else if (std::holds_alternative<stopping>(event)) {
        const std::scoped_lock lock(mutex_);
        started_ = false;
        stopping_ = true;
        players_.clear();
    } else if (const auto* came = std::get_if<joined>(&event)) {
        {
            const std::scoped_lock lock(mutex_);
            players_[key_of(came->who)] = online_player{.who = came->who, .since = now()};
        }
        if (!came->who.id.empty() && !came->who.name.empty()) accounts_->rename(came->who.id, came->who.name);
        tell_watchers(came->who);
    } else if (const auto* went = std::get_if<left>(&event)) {
        const std::scoped_lock lock(mutex_);
        const auto found = players_.find(key_of(went->who));
        if (found != players_.end()) {
            if (found->second.since) session = now() - *found->second.since;
            players_.erase(found);
        }
    } else if (std::holds_alternative<upgrade_started>(event)) {
        upgrade(0.0, std::nullopt);
        return;
    } else if (const auto* progress = std::get_if<upgrade_progress>(&event)) {
        upgrade(progress->done, std::nullopt);
        return;
    } else if (std::holds_alternative<upgrade_finished>(event)) {
        upgrade(1.0, std::nullopt);
        return;
    } else if (const auto* failed = std::get_if<upgrade_failed>(&event)) {
        upgrade(std::nullopt, failed->reason);
        return;
    } else if (const auto* rule = std::get_if<gamerule_changed>(&event)) {
        const std::scoped_lock lock(mutex_);
        auto& known = gamerules_[rule->key];
        known.second = rule->value;
        if (known.first.empty()) known.first = rule->value.is_boolean() ? "boolean" : "integer";
        return;
    }

    if (auto text = render_feed(event, config_.name, session, find_emote)) announce(std::move(*text));
    if (std::holds_alternative<started>(event) || std::holds_alternative<stopping>(event) || std::holds_alternative<joined>(event) ||
        std::holds_alternative<left>(event)) {
        mark_live_dirty();
    }
}

auto minecraft_server::feed_channels() const -> std::vector<dpp::snowflake> {
    std::vector<dpp::snowflake> channels;
    for (const dpp::snowflake guild : bot_->bootstrap().trusted_guilds) {
        if (const auto channel = util::parse_snowflake(bot_->settings().get(guild, setting_keys::feed_channel, ""))) {
            channels.push_back(*channel);
        }
    }
    return channels;
}

auto minecraft_server::announce(std::string text) -> void {
    for (const dpp::snowflake channel : feed_channels()) {
        bot_->post(events::send_message{
            .channel_id = channel, .content = text, .flags = dpp::m_suppress_notifications, .reply_to = {}, .what = "the Minecraft feed"});
    }
}

auto minecraft_server::tell_watchers(const player& who) -> void {
    if (!direct_message || who.name.empty()) return;
    const std::optional<linked_account> owner = who.id.empty() ? std::nullopt : accounts_->find(who.id);
    const auto steady = bot_->clock().steady_now();
    for (const dpp::snowflake watcher : watches_->watchers(who.name)) {
        // Nobody needs telling that they joined themselves.
        if (owner && owner->user_id == watcher) continue;
        {
            const std::scoped_lock lock(mutex_);
            const std::pair<dpp::snowflake, std::string> key{watcher, util::to_lower(who.name)};
            const auto last = told_.find(key);
            if (last != told_.end() && steady - last->second < watch_quiet) continue;
            told_[key] = steady;
        }
        direct_message(watcher, std::format("**{}** just joined **{}**", util::plain_text(who.name), util::plain_text(config_.name)));
    }
}

auto minecraft_server::upgrade(std::optional<double> progress, std::optional<std::string> failed) -> void {
    const auto steady = bot_->clock().steady_now();
    bool last = failed.has_value() || progress == 1.0;
    std::string text;
    if (failed) {
        text = render_upgrade_failed(config_.name, *failed);
    } else if (*progress >= 1.0) {
        text = render_upgrade_done(config_.name);
    } else {
        text = render_upgrade(config_.name, *progress);
    }
    {
        const std::scoped_lock lock(mutex_);
        const bool first = !failed && *progress == 0.0;
        if (!last && !first && upgrade_edited_ && steady - *upgrade_edited_ < upgrade_edit_interval) return;
        upgrade_edited_ = steady;
        if (first) upgrade_messages_.clear();
    }
    bot_->detach(upgrade_work(std::move(text), last), "the Minecraft world upgrade message");
}

auto minecraft_server::upgrade_work(std::string text, bool last) -> dpp::task<void> {
    std::vector<upgrade_message> known;
    {
        const std::scoped_lock lock(mutex_);
        known = upgrade_messages_;
        if (last) upgrade_messages_.clear();
    }
    if (known.empty()) {
        for (const dpp::snowflake channel : feed_channels()) {
            dpp::message posted(channel, text);
            posted.set_flags(dpp::m_suppress_notifications);
            auto sent = co_await bot_->gateway().send_message(std::move(posted));
            if (!sent.has_value() || last) continue;
            const std::scoped_lock lock(mutex_);
            upgrade_messages_.push_back({.channel = channel, .message = sent->id});
        }
        co_return;
    }
    for (const upgrade_message& each : known) {
        dpp::message edited(each.channel, text);
        edited.id = each.message;
        static_cast<void>(co_await bot_->gateway().edit_message(std::move(edited)));
    }
}

auto minecraft_server::view() const -> status_view {
    const std::scoped_lock lock(mutex_);
    status_view made{.name = config_.name,
                     .connected = connected_,
                     .started = started_,
                     .version = version_,
                     .players = {},
                     .perf = perf_,
                     .world = world_,
                     .unit_state = std::nullopt};
    for (const auto& [key, each] : players_) {
        made.players.push_back(each);
    }
    std::ranges::sort(made.players, [](const online_player& lhs, const online_player& rhs) {
        return util::to_lower(lhs.who.name) < util::to_lower(rhs.who.name);
    });
    return made;
}

auto minecraft_server::now() const -> std::chrono::sys_seconds {
    return std::chrono::floor<std::chrono::seconds>(bot_->clock().now());
}

auto minecraft_server::mark_live_dirty() -> void {
    {
        const std::scoped_lock lock(mutex_);
        if (live_pending_) return;
        live_pending_ = true;
    }
    // A few seconds' wait gathers a burst of joins into one edit.
    bot_->after(std::chrono::seconds{5}, "the Minecraft live status", [this] {
        {
            const std::scoped_lock lock(mutex_);
            live_pending_ = false;
        }
        bot_->detach(update_live(), "updating the Minecraft live status");
    });
}

auto minecraft_server::update_live() -> dpp::task<void> {
    const std::string text = render_status(view(), now()) + std::format("\n-# updated <t:{}:R>", now().time_since_epoch().count());
    for (const dpp::snowflake guild : bot_->bootstrap().trusted_guilds) {
        const std::string where = bot_->settings().get(guild, setting_keys::status_message, "");
        const std::size_t slash = where.find('/');
        if (slash == std::string::npos) continue;
        const auto channel = util::parse_snowflake(std::string_view(where).substr(0, slash));
        const auto message = util::parse_snowflake(std::string_view(where).substr(slash + 1));
        if (!channel || !message) continue;
        dpp::message edited(*channel, text);
        edited.id = *message;
        auto done = co_await bot_->gateway().edit_message(std::move(edited));
        if (!done.has_value() && done.error().http_status == 404) {
            util::log().info("the Minecraft live status message in guild {} is gone; forgetting it", guild);
            static_cast<void>(bot_->settings().erase(guild, setting_keys::status_message));
        }
    }
}

auto minecraft_server::broadcast(std::string text) -> dpp::task<void> {
    static_cast<void>(
        co_await call(methods::system_message, nlohmann::json::array({{{"message", message_object(text)}, {"overlay", false}}})));
}

// --------------------------------------------------------------------------
// Commands
// --------------------------------------------------------------------------

auto minecraft_server::status() -> dpp::task<reply> {
    if (config_.management_url.empty()) co_return refuse("there's no Minecraft server in my config");
    if (connected()) {
        if (offers(methods::performance)) {
            auto read = co_await call(methods::performance);
            const std::scoped_lock lock(mutex_);
            if (read.has_value()) perf_ = parse_performance(*read);
        }
        if (offers(methods::world)) {
            auto read = co_await call(methods::world);
            const std::scoped_lock lock(mutex_);
            if (read.has_value()) world_ = parse_world(*read);
        }
        co_return answer(render_status(view(), now()));
    }
    status_view shown = view();
    if (!control_words_.empty()) {
        if (auto state = co_await run_control(control_action::status); state.has_value()) shown.unit_state = unit_state(*state);
    }
    co_return answer(render_status(shown, now()));
}

auto minecraft_server::start(std::string by) -> dpp::task<reply> {
    if (control_words_.empty()) co_return refuse("i have no way to start it: there's no `control_command` in my config");
    if (connected()) {
        const std::scoped_lock lock(mutex_);
        if (started_) co_return refuse(std::format("**{}** is already running", util::plain_text(config_.name)));
    }
    util::log().info("{} started the Minecraft server {} from Discord", by, config_.name);
    auto done = co_await run_control(control_action::start);
    if (!done.has_value()) co_return refuse(std::format("couldn't start it: {}", done.error()));
    co_return answer(std::format("starting **{}**. The feed will say when it's up.", util::plain_text(config_.name)));
}

auto minecraft_server::stop(std::string by) -> dpp::task<reply> {
    util::log().info("{} stopped the Minecraft server {} from Discord", by, config_.name);
    if (connected()) {
        co_await broadcast(std::format("The server is stopping, asked for from Discord by {}.", by));
        auto stopped = co_await call(methods::stop);
        if (stopped.has_value()) {
            co_return answer(std::format("stopping **{}**. `/mcadmin start` brings it back.", util::plain_text(config_.name)));
        }
        if (control_words_.empty()) co_return refuse(std::format("couldn't stop it: {}", describe(stopped.error())));
    }
    if (control_words_.empty()) co_return refuse("i can't reach the server, and there's no `control_command` in my config");
    auto done = co_await run_control(control_action::stop);
    if (!done.has_value()) co_return refuse(std::format("couldn't stop it: {}", done.error()));
    co_return answer(std::format("stopped **{}**", util::plain_text(config_.name)));
}

auto minecraft_server::restart(std::string by, std::string reason) -> dpp::task<reply> {
    util::log().info("{} restarted the Minecraft server {} from Discord", by, config_.name);
    const std::string why = reason.empty() ? std::format("asked for from Discord by {}", by) : std::format("{} ({})", reason, by);
    if (connected() && offers(methods::restart)) {
        auto scheduled = co_await call(methods::restart, nlohmann::json::array({why}));
        if (scheduled.has_value()) {
            if (*scheduled == false) co_return refuse("a restart is already on its way");
            co_return answer(std::format("restarting **{}** once lati-core has warned everyone. The feed will say when it's back.",
                                         util::plain_text(config_.name)));
        }
        util::log().warn("lati-core couldn't restart the server ({}); trying the control command", describe(scheduled.error()));
    }
    if (control_words_.empty()) co_return refuse("i have no way to restart it: there's no `control_command` in my config");
    if (connected()) co_await broadcast(std::format("The server is restarting: {}.", why));
    auto done = co_await run_control(control_action::restart);
    if (!done.has_value()) co_return refuse(std::format("couldn't restart it: {}", done.error()));
    co_return answer(std::format("restarting **{}**. The feed will say when it's back.", util::plain_text(config_.name)));
}

auto minecraft_server::save() -> dpp::task<reply> {
    auto saved = co_await call(methods::save, nlohmann::json::array({true}));
    if (!saved.has_value()) co_return refuse(std::format("couldn't save: {}", describe(saved.error())));
    co_return answer("saved the world");
}

auto minecraft_server::console(std::string command, std::string by) -> dpp::task<reply> {
    if (!rcon_) co_return refuse("there's no `rcon_address` in my config");
    if (rcon_password_.empty()) co_return refuse("there's no RCON password in my environment");
    std::string trimmed(util::trim(command));
    if (trimmed.starts_with('/')) trimmed.erase(0, 1);
    if (trimmed.empty()) co_return refuse("which command?");
    util::log().info("{} ran a Minecraft console command: {}", by, trimmed);

    auto ran = co_await rcon_worker_.run<std::expected<std::string, std::string>>(
        [where = *rcon_, password = rcon_password_, trimmed] { return run_rcon(where, password, trimmed, rcon_timeout); });
    if (!ran.has_value()) co_return refuse(ran.error());
    if (ran->empty()) co_return answer(std::format("ran `/{}`; it said nothing", util::truncate(trimmed, 200)));
    co_return answer(std::format("`/{}`\n{}", util::truncate(trimmed, 200), code_block(*ran)));
}

auto minecraft_server::kick(std::string name, std::string reason) -> dpp::task<reply> {
    nlohmann::json kicked_player = {{"player", {{"name", name}}}};
    if (!reason.empty()) kicked_player["message"] = message_object(reason);
    auto kicked = co_await call(methods::kick, nlohmann::json::array({nlohmann::json::array({kicked_player})}));
    if (!kicked.has_value()) co_return refuse(std::format("couldn't kick them: {}", describe(kicked.error())));
    if (!kicked->is_array() || kicked->empty()) co_return refuse(std::format("nobody called **{}** is on", util::plain_text(name)));
    co_return answer(std::format("kicked **{}**", util::plain_text(name)));
}

auto minecraft_server::ban(std::string name, std::string reason, std::optional<std::int64_t> hours, std::string by) -> dpp::task<reply> {
    nlohmann::json banned = {{"player", {{"name", name}}}, {"source", std::format("Discord: {}", by)}};
    if (!reason.empty()) banned["reason"] = reason;
    if (hours) banned["expires"] = iso_instant(now() + std::chrono::hours(*hours));
    auto added = co_await call(methods::ban_add, nlohmann::json::array({nlohmann::json::array({banned})}));
    if (!added.has_value()) co_return refuse(std::format("couldn't ban them: {}", describe(added.error())));
    if (hours) co_return answer(std::format("banned **{}** for {}h", util::plain_text(name), *hours));
    co_return answer(std::format("banned **{}**", util::plain_text(name)));
}

auto minecraft_server::unban(std::string name) -> dpp::task<reply> {
    auto removed = co_await call(methods::ban_remove, nlohmann::json::array({nlohmann::json::array({{{"name", name}}})}));
    if (!removed.has_value()) co_return refuse(std::format("couldn't unban them: {}", describe(removed.error())));
    co_return answer(std::format("unbanned **{}**", util::plain_text(name)));
}

auto minecraft_server::bans() -> dpp::task<reply> {
    auto listed = co_await call(methods::bans);
    if (!listed.has_value()) co_return refuse(std::format("couldn't read the bans: {}", describe(listed.error())));
    if (!listed->is_array() || listed->empty()) co_return answer("nobody's banned");
    std::vector<std::string> lines;
    for (const nlohmann::json& each : *listed) {
        lines.push_back(render_ban(each));
    }
    co_return answer(std::format("**Banned ({})**\n", lines.size()) + util::fit_lines(lines, reply_limit));
}

auto minecraft_server::settings() -> dpp::task<reply> {
    std::vector<std::string> lines;
    for (const setting_info& each : server_settings()) {
        auto value = co_await call(std::format("{}{}", methods::settings_prefix, each.name));
        if (!value.has_value()) co_return refuse(std::format("couldn't read the settings: {}", describe(value.error())));
        lines.push_back(std::format("`{}` **{}** — {}", each.name, util::plain_text(show_value(*value)), each.description));
    }
    co_return answer(std::format("**{}'s settings**\n", util::plain_text(config_.name)) + util::fit_lines(lines, reply_limit));
}

auto minecraft_server::set_setting(std::string name, std::string value) -> dpp::task<reply> {
    const setting_info* setting = find_setting(name);
    if (setting == nullptr) co_return refuse(std::format("i can't change `{}`", util::plain_text(name)));
    auto parsed = parse_setting_value(*setting, value);
    if (!parsed.has_value()) co_return refuse(std::format("`{}` can't be that: {}", setting->name, parsed.error()));
    auto set = co_await call(std::format("{}{}/set", methods::settings_prefix, setting->name), nlohmann::json::array({*parsed}));
    if (!set.has_value()) co_return refuse(std::format("couldn't change it: {}", describe(set.error())));
    co_return answer(std::format("`{}` is now **{}**", setting->name, util::plain_text(show_value(*set))));
}

auto minecraft_server::gamerules(std::string rule) -> dpp::task<reply> {
    if (!co_await read_gamerules()) co_return refuse("couldn't read the game rules: is the server up?");
    const std::scoped_lock lock(mutex_);
    if (!rule.empty()) {
        const auto found = gamerules_.find(util::to_lower(util::trim(rule)));
        if (found == gamerules_.end()) co_return refuse(std::format("there's no game rule `{}`", util::plain_text(rule)));
        co_return answer(std::format("`{}` is **{}**", found->first, util::plain_text(show_value(found->second.second))));
    }
    std::string listed;
    for (const auto& [key, rule_value] : gamerules_) {
        if (!listed.empty()) listed += " · ";
        listed += std::format("`{}` {}", key, show_value(rule_value.second));
    }
    co_return answer(util::truncate(std::format("**Game rules**\n{}", listed), reply_limit));
}

auto minecraft_server::set_gamerule(std::string rule, std::string value) -> dpp::task<reply> {
    std::string key = util::to_lower(util::trim(rule));
    std::string type;
    for (int attempt = 0; attempt < 2 && type.empty(); ++attempt) {
        {
            const std::scoped_lock lock(mutex_);
            if (const auto found = gamerules_.find(key); found != gamerules_.end()) type = found->second.first;
        }
        if (type.empty() && attempt == 0 && !co_await read_gamerules()) co_return refuse("couldn't read the game rules: is the server up?");
    }
    if (type.empty()) co_return refuse(std::format("there's no game rule `{}`", util::plain_text(rule)));
    auto parsed = parse_gamerule_value(type, value);
    if (!parsed.has_value()) co_return refuse(std::format("`{}` can't be that: {}", key, parsed.error()));
    auto updated = co_await call(methods::gamerule_update, nlohmann::json::array({{{"key", key}, {"value", *parsed}}}));
    if (!updated.has_value()) co_return refuse(std::format("couldn't change it: {}", describe(updated.error())));
    co_return answer(std::format("`{}` is now **{}**", key, util::plain_text(show_value(updated->value("value", *parsed)))));
}

auto minecraft_server::link(dpp::snowflake user, std::string name, dpp::snowflake by) -> dpp::task<reply> {
    name = std::string(util::trim(name));
    if (!valid_player_name(name)) co_return refuse("that isn't a Minecraft name: 1 to 16 letters, digits and underscores");

    auto looked_up = co_await bot_->http().send(ports::http_request{.url = "https://api.mojang.com/users/profiles/minecraft/" + name,
                                                                    .method = ports::http_method::get,
                                                                    .body = {},
                                                                    .content_type = {},
                                                                    .headers = {}});
    if (!looked_up.has_value()) co_return refuse("couldn't ask Mojang about that name; try again in a bit");
    if (looked_up->status == 204 || looked_up->status == 404) {
        co_return refuse(std::format("no Minecraft account is called **{}**", util::plain_text(name)));
    }
    const nlohmann::json profile = nlohmann::json::parse(looked_up->body, nullptr, false);
    if (looked_up->status != 200 || !profile.is_object() || !profile.contains("id")) {
        co_return refuse(std::format("Mojang gave an answer i can't read (HTTP {}); try again in a bit", looked_up->status));
    }
    const player account{.id = hyphenate(profile.value("id", std::string())), .name = profile.value("name", name)};

    if (const auto other =
            accounts_->link({.user_id = user, .uuid = account.id, .name = account.name, .linked_at = now(), .linked_by = by})) {
        co_return refuse(std::format("**{}** is already linked to <@{}>", util::plain_text(account.name), other->str()));
    }
    util::log().info("Minecraft account {} ({}) linked to {} by {}", account.name, account.id, user, by);

    if (!connected()) {
        co_return answer(std::format("linked **{}**. I can't reach the server right now; I'll put it on the allowlist when I can.",
                                     util::plain_text(account.name)));
    }
    auto added = co_await call(methods::allowlist_add, nlohmann::json::array({nlohmann::json::array({to_json(account)})}));
    if (!added.has_value()) {
        co_return answer(std::format("linked **{}**, but couldn't allowlist it yet ({}); I'll try again when the server next starts.",
                                     util::plain_text(account.name), describe(added.error())));
    }
    co_return answer(std::format("linked **{}** and put it on the allowlist", util::plain_text(account.name)));
}

auto minecraft_server::unlink(std::string name, std::optional<dpp::snowflake> owner) -> dpp::task<reply> {
    const auto removed = accounts_->unlink(util::trim(name), owner);
    if (!removed) {
        co_return refuse(owner ? std::format("you have no linked account called **{}**", util::plain_text(name))
                               : std::format("nobody has a linked account called **{}**", util::plain_text(name)));
    }
    util::log().info("Minecraft account {} ({}) unlinked from {}", removed->name, removed->uuid, removed->user_id);
    auto taken_off =
        co_await call(methods::allowlist_remove,
                      nlohmann::json::array({nlohmann::json::array({to_json(player{.id = removed->uuid, .name = removed->name})})}));
    if (!taken_off.has_value()) {
        co_return answer(
            std::format("unlinked **{}**, but couldn't take it off the allowlist ({}). An admin can, with "
                        "`/mcadmin command whitelist remove {}`.",
                        util::plain_text(removed->name), describe(taken_off.error()), removed->name));
    }
    co_return answer(std::format("unlinked **{}** and took it off the allowlist", util::plain_text(removed->name)));
}

auto minecraft_server::accounts(std::optional<dpp::snowflake> user) const -> reply {
    const std::vector<linked_account> linked = user ? accounts_->of(*user) : accounts_->all();
    if (linked.empty()) {
        return answer(user ? "no Minecraft accounts are linked to you. `/mc link` adds one." : "nobody has linked a Minecraft account yet");
    }
    std::vector<std::string> lines;
    for (const linked_account& each : linked) {
        if (user) {
            lines.push_back(
                std::format("**{}** · linked <t:{}:d>", util::plain_text(each.name), each.linked_at.time_since_epoch().count()));
        } else {
            lines.push_back(std::format("**{}** · <@{}>", util::plain_text(each.name), each.user_id.str()));
        }
    }
    return answer(std::format("**Linked accounts ({})**\n", lines.size()) + util::fit_lines(lines, reply_limit));
}

auto minecraft_server::watch(dpp::snowflake user, std::string name) -> reply {
    name = std::string(util::trim(name));
    if (!name.empty() && !valid_player_name(name)) return refuse("that isn't a Minecraft name");
    const bool added = watches_->add(user, name);
    const std::string who = name.empty() ? std::string("anyone") : std::format("**{}**", util::plain_text(name));
    if (!added) return answer(std::format("you're already told when {} joins", who));
    return answer(std::format("i'll DM you when {} joins **{}**", who, util::plain_text(config_.name)));
}

auto minecraft_server::unwatch(dpp::snowflake user, std::string name) -> reply {
    name = std::string(util::trim(name));
    const std::string who = name.empty() ? std::string("anyone") : std::format("**{}**", util::plain_text(name));
    if (!watches_->remove(user, name)) return refuse(std::format("you weren't watching for {}", who));
    return answer(std::format("you won't be told when {} joins any more", who));
}

auto minecraft_server::watches(dpp::snowflake user) const -> reply {
    const std::vector<std::string> watched = watches_->of(user);
    if (watched.empty()) return answer("you aren't watching for anyone. `/mc watch` does.");
    std::string listed;
    for (const std::string& each : watched) {
        if (!listed.empty()) listed += ", ";
        listed += each.empty() ? std::string("anyone") : util::plain_text(each);
    }
    return answer(std::format("you're told when these join: {}", listed));
}

auto minecraft_server::set_feed(dpp::snowflake guild, std::optional<dpp::snowflake> channel, bool bridge) -> reply {
    if (!channel) {
        static_cast<void>(bot_->settings().erase(guild, setting_keys::feed_channel));
        static_cast<void>(bot_->settings().erase(guild, setting_keys::bridge));
        return answer("the Minecraft feed is off here");
    }
    bot_->settings().set(guild, setting_keys::feed_channel, channel->str());
    bot_->settings().set_bool(guild, setting_keys::bridge, bridge);
    if (bridge) return answer(std::format("the Minecraft feed goes to <#{}>, and what's said there goes into the game", channel->str()));
    return answer(std::format("the Minecraft feed goes to <#{}>", channel->str()));
}

auto minecraft_server::post_live_status(dpp::snowflake guild, dpp::snowflake channel) -> dpp::task<reply> {
    const std::string old = bot_->settings().get(guild, setting_keys::status_message, "");
    dpp::message posted(channel, render_status(view(), now()));
    posted.set_flags(dpp::m_suppress_notifications);
    auto sent = co_await bot_->gateway().send_message(std::move(posted));
    if (!sent.has_value()) co_return refuse(std::format("couldn't post it here: {}", sent.error().message));
    bot_->settings().set(guild, setting_keys::status_message, std::format("{}/{}", channel.str(), sent->id.str()));
    if (const std::size_t slash = old.find('/'); slash != std::string::npos) {
        const auto old_channel = util::parse_snowflake(std::string_view(old).substr(0, slash));
        const auto old_message = util::parse_snowflake(std::string_view(old).substr(slash + 1));
        if (old_channel && old_message) static_cast<void>(co_await bot_->gateway().delete_message(*old_channel, *old_message));
    }
    co_return answer("posted. It keeps itself up to date.");
}

auto minecraft_server::bridged(dpp::snowflake guild, dpp::snowflake channel) const -> bool {
    if (std::ranges::find(bot_->bootstrap().trusted_guilds, guild) == bot_->bootstrap().trusted_guilds.end()) return false;
    const auto feed = util::parse_snowflake(bot_->settings().get(guild, setting_keys::feed_channel, ""));
    return feed == channel && bot_->settings().get_bool(guild, setting_keys::bridge, false);
}

auto minecraft_server::relay_to_game(std::string author, std::string text) -> void {
    {
        const std::scoped_lock lock(mutex_);
        if (!connected_ || !started_ || players_.empty()) return;
    }
    if (offers(methods::styled_message)) {
        rpc_.call(methods::styled_message, nlohmann::json::array({{{"component", bridge_component(author, text)}, {"overlay", false}}}),
                  bot_->clock().steady_now() + call_timeout, [](const rpc_result&) {});
        return;
    }
    rpc_.call(methods::system_message,
              nlohmann::json::array({{{"message", message_object(bridge_literal(author, text))}, {"overlay", false}}}),
              bot_->clock().steady_now() + call_timeout, [](const rpc_result&) {});
}

auto minecraft_server::online_names() const -> std::vector<std::string> {
    const std::scoped_lock lock(mutex_);
    std::vector<std::string> names;
    for (const auto& [key, each] : players_) {
        if (!each.who.name.empty()) names.push_back(each.who.name);
    }
    std::ranges::sort(names);
    return names;
}

auto minecraft_server::gamerule_keys() const -> std::vector<std::string> {
    const std::scoped_lock lock(mutex_);
    std::vector<std::string> keys;
    for (const auto& [key, rule] : gamerules_) {
        keys.push_back(key);
    }
    return keys;
}

auto minecraft_server::linked_names(std::optional<dpp::snowflake> user) const -> std::vector<std::string> {
    std::vector<std::string> names;
    for (const linked_account& each : user ? accounts_->of(*user) : accounts_->all()) {
        names.push_back(each.name);
    }
    std::ranges::sort(names);
    return names;
}

} // namespace latibot::minecraft
