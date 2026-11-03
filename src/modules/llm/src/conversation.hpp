#pragma once

#include "ask.hpp"

#include <dpp/snowflake.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace latibot::ports {
class clock;
}

namespace latibot::llm {

// Conversation mode (src/modules/llm/docs/Language_Model.md §2.10): once
// the bot, or one of its personas, has answered someone, it keeps an ear on
// the channel for a while, and joins in where a cheap check says a message
// is for it.

/// A guild's conversation settings, from `llm_settings`.
struct conversation_rules {
    /// Off until `/llm conversation on`: every check costs a little.
    bool enabled = false;

    /// How long a window stays open after the bot's latest reply.
    std::chrono::seconds quiet_after{600};

    /// The most replies it makes in one window without being addressed.
    int replies = 30;

    /// How long a window lasts at most, however lively.
    std::chrono::seconds longest{3600};

    /// The longest it waits for somebody to stop typing before it checks.
    std::chrono::seconds typing_wait{6};
};

/// What the model was given for the latest answer in a conversation, as it
/// was given: everyone in it is an alias, never an id or a name
/// (src/modules/llm/docs/Language_Model.md §2.10, §3.8). Kept so that
/// `/llm conversation view` can show what the model is working from.
struct conversation_snapshot {
    /// The message answered.
    dpp::snowflake message_id{};
    approach how = approach::addressed;
    std::string model{};
    std::chrono::sys_seconds at{};

    /// The request's parts: the fixed instructions and documents, then the
    /// memories and the time, then the transcript and the message to answer.
    std::string instructions{};
    std::string context{};
    std::string transcript{};

    /// How many earlier messages the transcript was made from, before any
    /// were cut to fit its budget.
    std::size_t earlier_messages = 0;

    /// What the model wrote back, before the names were put back in.
    std::string answer{};

    /// The tools it ran, in order.
    std::vector<std::string> tools_run{};
};

/// One open conversation, as the commands show it.
struct conversation_info {
    dpp::snowflake guild{};
    dpp::snowflake channel{};

    /// Who is talking: a persona's id, or 0 for LatiBot.
    std::int64_t persona = 0;

    std::chrono::sys_seconds started{};
    std::chrono::sys_seconds last_reply{};

    /// When it closes if nobody talks to it: the quiet time after the last
    /// reply, or its longest, whichever comes first.
    std::chrono::sys_seconds closes{};

    /// Replies it joined in with unprompted, against the window's cap.
    int unprompted = 0;

    /// What the model was given last; nothing before its first answer was
    /// kept, which is after a restart.
    std::optional<conversation_snapshot> latest{};
};

/// Whether `text` names the bot anywhere, as a whole word: "thanks latibot"
/// and "what do you think, LatiBot?", but not "latibots".
[[nodiscard]] auto names_bot(std::string_view text, std::string_view bot_name) -> bool;

/// The conversations, at most one per channel for each speaker: LatiBot,
/// `persona` 0, and each persona by its id (src/modules/llm/docs/Language_Model.md
/// §2.11). Each keeps its own limits. Thread-safe.
class conversation_windows {
public:
    explicit conversation_windows(ports::clock& clock) : clock_(&clock) {}

    /// The speaker answered someone who addressed it, or named it: a fresh
    /// window, whatever was open before. `guild` is the channel's, for
    /// listing a server's conversations.
    auto opened(dpp::snowflake channel, std::int64_t persona = 0, dpp::snowflake guild = {}) -> void;

    /// The speaker joined in without being addressed: the window stays open
    /// longer, and is one reply nearer its cap.
    auto joined_in(dpp::snowflake channel, std::int64_t persona = 0, dpp::snowflake guild = {}) -> void;

    /// Keeps what the model was given for the speaker's latest answer in
    /// `channel`, replacing what was kept before. Nothing without a window.
    auto remember(dpp::snowflake channel, std::int64_t persona, conversation_snapshot latest) -> void;

    /// The conversations open in `guild` under `rules`, by channel, then
    /// LatiBot before the personas. None while conversation mode is off.
    [[nodiscard]] auto open_in(dpp::snowflake guild, const conversation_rules& rules) const -> std::vector<conversation_info>;

    /// One open conversation, or nothing when it is not open.
    [[nodiscard]] auto find(dpp::snowflake channel, std::int64_t persona, const conversation_rules& rules) const
        -> std::optional<conversation_info>;

    /// Ends the speaker's conversation in `channel` now, as if it had gone
    /// quiet: it joins in nothing more until someone addresses it again.
    /// False when there was none.
    auto close(dpp::snowflake channel, std::int64_t persona) -> bool;

    /// Whether the speaker's window is open in `channel`: the guild has
    /// conversation mode on, the speaker replied there recently enough, and
    /// neither of the window's limits is reached.
    [[nodiscard]] auto open(dpp::snowflake channel, const conversation_rules& rules, std::int64_t persona = 0) const -> bool;

    /// Of `speakers` whose windows are open in `channel`, the one that
    /// replied last: who a message nobody named is most likely for.
    [[nodiscard]] auto latest_open(dpp::snowflake channel, const conversation_rules& rules, std::span<const std::int64_t> speakers) const
        -> std::optional<std::int64_t>;

private:
    struct window {
        std::chrono::steady_clock::time_point started;
        std::chrono::steady_clock::time_point last_reply;
        int unprompted = 0;
        dpp::snowflake guild{};
        std::optional<conversation_snapshot> latest{};
    };

    [[nodiscard]] static auto still_open(const window& open, std::chrono::steady_clock::time_point now, const conversation_rules& rules)
        -> bool;

    /// A window as the commands show it, its times on the wall clock.
    [[nodiscard]] auto info(dpp::snowflake channel, std::int64_t persona, const window& open, const conversation_rules& rules) const
        -> conversation_info;

    ports::clock* clock_;
    mutable std::mutex mutex_;
    std::map<std::pair<dpp::snowflake, std::int64_t>, window> windows_;
};

/// Who is typing in each channel, and each person's latest message there.
/// Thread-safe.
///
/// Discord says when somebody starts typing, and not when they stop: it
/// shows them typing for ten seconds, or until they send something.
class channel_activity {
public:
    explicit channel_activity(ports::clock& clock) : clock_(&clock) {}

    auto started_typing(dpp::snowflake channel, dpp::snowflake user) -> void;

    /// `user` sent `message`: they have stopped typing, and that is their
    /// latest message.
    auto posted(dpp::snowflake channel, dpp::snowflake user, dpp::snowflake message) -> void;

    [[nodiscard]] auto anyone_typing(dpp::snowflake channel) const -> bool;

    /// Whether `message` is still `user`'s latest in `channel`. A newer one
    /// stands in for it, since it comes with it in the transcript.
    [[nodiscard]] auto is_latest(dpp::snowflake channel, dpp::snowflake user, dpp::snowflake message) const -> bool;

private:
    using key = std::pair<dpp::snowflake, dpp::snowflake>;

    ports::clock* clock_;
    mutable std::mutex mutex_;
    std::map<key, std::chrono::steady_clock::time_point> typing_;
    std::map<key, dpp::snowflake> latest_;
};

/// How long Discord shows somebody typing after they start.
inline constexpr std::chrono::seconds typing_shown_for{10};

} // namespace latibot::llm
