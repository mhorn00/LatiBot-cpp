#pragma once

#include "accounts.hpp"
#include "control.hpp"
#include "core/util/blocking_worker.hpp"
#include "events.hpp"
#include "minecraft_config.hpp"
#include "rcon.hpp"
#include "render.hpp"
#include "rpc.hpp"

#include <dpp/coro/task.h>
#include <dpp/snowflake.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::modules {
class host;
}

namespace latibot::minecraft {

/// The per-server settings this module keeps (src/modules/minecraft/docs/Minecraft.md §6).
namespace setting_keys {
/// The channel the feed goes to.
inline constexpr std::string_view feed_channel = "minecraft.feed_channel";
/// Whether what's said in the feed channel goes into the game.
inline constexpr std::string_view bridge = "minecraft.bridge";
/// The live status message, as "channel/message".
inline constexpr std::string_view status_message = "minecraft.status_message";
} // namespace setting_keys

/// What a command says back: its answer, or why it couldn't.
struct reply {
    std::string text;
    bool refused = false;
};

[[nodiscard]] inline auto answer(std::string text) -> reply {
    return {.text = std::move(text), .refused = false};
}
[[nodiscard]] inline auto refuse(std::string text) -> reply {
    return {.text = std::move(text), .refused = true};
}

/// The Minecraft server, as the bot knows it, and everything the commands do
/// to it (src/modules/minecraft/docs/Minecraft.md).
///
/// Thread-safe. Frames arrive on the WebSocket's thread, commands on
/// Discord's, timers on the bot's.
class minecraft_server {
public:
    /// The environment's secrets go in `secret` and `rcon_password`.
    minecraft_server(modules::host& bot, minecraft_config config, std::string secret, std::string rcon_password, account_store& accounts,
                     watch_store& watches);

    minecraft_server(const minecraft_server&) = delete;
    auto operator=(const minecraft_server&) -> minecraft_server& = delete;
    minecraft_server(minecraft_server&&) = delete;
    auto operator=(minecraft_server&&) -> minecraft_server& = delete;
    ~minecraft_server();

    // ------------------------------------------------------------------
    // The connection
    // ------------------------------------------------------------------

    /// Where calls go: the WebSocket, or a test's; nothing to stop sending,
    /// before the transport goes.
    auto use(rpc_transport* transport) -> void;

    auto on_open() -> void;
    auto on_closed() -> void;
    auto on_text(std::string_view text) -> void;

    /// Every few seconds: ends calls that took too long, and says when
    /// contact has been lost for a while.
    auto sweep() -> void;

    /// Every minute: reads the state again, and brings the live status
    /// messages up to date.
    auto refresh() -> dpp::task<void>;

    /// Sends a DM, for the watches. Set by the module; tests capture it.
    std::function<void(dpp::snowflake user, std::string text)> direct_message;

    /// The emotes chat in the feed can show, from the bot's copies; unset,
    /// `:name:` stays text (src/modules/minecraft/docs/Minecraft.md §4.1).
    emote_lookup find_emote;

    // ------------------------------------------------------------------
    // What the commands do
    // ------------------------------------------------------------------

    [[nodiscard]] auto status() -> dpp::task<reply>;
    [[nodiscard]] auto start(std::string by) -> dpp::task<reply>;
    [[nodiscard]] auto stop(std::string by) -> dpp::task<reply>;
    [[nodiscard]] auto restart(std::string by, std::string reason) -> dpp::task<reply>;
    [[nodiscard]] auto save() -> dpp::task<reply>;
    [[nodiscard]] auto console(std::string command, std::string by) -> dpp::task<reply>;

    [[nodiscard]] auto kick(std::string name, std::string reason) -> dpp::task<reply>;
    [[nodiscard]] auto ban(std::string name, std::string reason, std::optional<std::int64_t> hours, std::string by) -> dpp::task<reply>;
    [[nodiscard]] auto unban(std::string name) -> dpp::task<reply>;
    [[nodiscard]] auto bans() -> dpp::task<reply>;

    [[nodiscard]] auto settings() -> dpp::task<reply>;
    [[nodiscard]] auto set_setting(std::string name, std::string value) -> dpp::task<reply>;
    [[nodiscard]] auto gamerules(std::string rule) -> dpp::task<reply>;
    [[nodiscard]] auto set_gamerule(std::string rule, std::string value) -> dpp::task<reply>;

    [[nodiscard]] auto link(dpp::snowflake user, std::string name, dpp::snowflake by) -> dpp::task<reply>;
    [[nodiscard]] auto unlink(std::string name, std::optional<dpp::snowflake> owner) -> dpp::task<reply>;
    [[nodiscard]] auto accounts(std::optional<dpp::snowflake> user) const -> reply;

    [[nodiscard]] auto watch(dpp::snowflake user, std::string name) -> reply;
    [[nodiscard]] auto unwatch(dpp::snowflake user, std::string name) -> reply;
    [[nodiscard]] auto watches(dpp::snowflake user) const -> reply;

    [[nodiscard]] auto set_feed(dpp::snowflake guild, std::optional<dpp::snowflake> channel, bool bridge) -> reply;
    [[nodiscard]] auto post_live_status(dpp::snowflake guild, dpp::snowflake channel) -> dpp::task<reply>;

    /// Something said in a bridged feed channel, into the game.
    auto relay_to_game(std::string author, std::string text) -> void;
    /// Whether `channel` in `guild` is bridged to the game.
    [[nodiscard]] auto bridged(dpp::snowflake guild, dpp::snowflake channel) const -> bool;

    // ------------------------------------------------------------------
    // For completions
    // ------------------------------------------------------------------

    [[nodiscard]] auto online_names() const -> std::vector<std::string>;
    [[nodiscard]] auto gamerule_keys() const -> std::vector<std::string>;
    /// Linked accounts' names: `user`'s, or everybody's.
    [[nodiscard]] auto linked_names(std::optional<dpp::snowflake> user) const -> std::vector<std::string>;

    [[nodiscard]] auto name() const -> const std::string& { return config_.name; }
    [[nodiscard]] auto connected() const -> bool;
    [[nodiscard]] auto offers(std::string_view method) const -> bool;

private:
    /// Forwards to the transport `use` set.
    class relay final : public rpc_transport {
    public:
        std::atomic<rpc_transport*> target = nullptr;
        auto send(std::string text) -> bool override {
            rpc_transport* const to = target.load();
            return to != nullptr && to->send(std::move(text));
        }
    };

    struct upgrade_message {
        dpp::snowflake channel;
        dpp::snowflake message;
    };

    [[nodiscard]] auto call(std::string_view method, nlohmann::json params = nullptr) -> dpp::task<rpc_result>;
    [[nodiscard]] auto run_control(control_action action) -> dpp::task<std::expected<std::string, std::string>>;

    auto on_notification(std::string_view method, const nlohmann::json& params) -> void;
    auto handle(const server_event& event) -> void;
    auto connected_work() -> dpp::task<void>;
    auto read_gamerules() -> dpp::task<bool>;
    auto reconcile_allowlist() -> dpp::task<void>;
    auto announce(std::string text) -> void;
    auto tell_watchers(const player& who) -> void;
    auto upgrade(std::optional<double> progress, std::optional<std::string> failed) -> void;
    auto upgrade_work(std::string text, bool last) -> dpp::task<void>;
    auto mark_live_dirty() -> void;
    auto update_live() -> dpp::task<void>;
    auto broadcast(std::string text) -> dpp::task<void>;

    [[nodiscard]] auto feed_channels() const -> std::vector<dpp::snowflake>;
    [[nodiscard]] auto view() const -> status_view;
    [[nodiscard]] auto now() const -> std::chrono::sys_seconds;

    modules::host* bot_;
    minecraft_config config_;
    std::string secret_;
    std::string rcon_password_;
    std::optional<rcon_endpoint> rcon_;
    std::vector<std::string> control_words_;
    account_store* accounts_;
    watch_store* watches_;

    relay relay_;
    rpc_client rpc_;

    mutable std::mutex mutex_;
    bool connected_ = false;
    bool started_ = false;
    std::string version_;
    /// Who's on, by id or name, and since when, when the bot saw them join.
    std::map<std::string, online_player> players_;
    std::set<std::string> methods_;
    /// Each rule's type and value, as the server last said.
    std::map<std::string, std::pair<std::string, nlohmann::json>> gamerules_;
    std::optional<performance> perf_;
    std::optional<world_info> world_;

    /// The server said it was stopping, so a closed connection is expected.
    bool stopping_ = false;
    /// When contact was lost without warning, until it is said.
    std::optional<std::chrono::steady_clock::time_point> lost_at_;
    bool lost_announced_ = false;

    std::vector<upgrade_message> upgrade_messages_;
    std::optional<std::chrono::steady_clock::time_point> upgrade_edited_;
    bool live_pending_ = false;
    /// When each watcher was last told about each player, so someone
    /// reconnecting doesn't DM them every time.
    std::map<std::pair<dpp::snowflake, std::string>, std::chrono::steady_clock::time_point> told_;

    /// Last, so their threads stop before anything they use goes.
    util::blocking_worker rcon_worker_;
    util::blocking_worker control_worker_;
};

} // namespace latibot::minecraft
