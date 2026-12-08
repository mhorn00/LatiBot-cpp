#pragma once

#include "links/replacement_format.hpp"
#include "links/replacements.hpp"
#include "links/url_rules.hpp"

#include <dpp/message.h>
#include <dpp/snowflake.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace latibot::ports {
class clock;
}

namespace latibot::events {

/// How long one attempt gets to produce a preview before the next is tried
/// (src/modules/links/docs/Url_Replacement.md §2.3). One value for every guild until
/// somebody needs another.
inline constexpr std::chrono::seconds embed_timeout{6};

/// Tries per mirror on a fresh replacement: `alt1, alt1, alt2, alt2, …`
/// (src/modules/links/docs/Url_Replacement.md §2.3). A slow first fetch is common
/// enough to be worth a second chance before giving up on a mirror.
inline constexpr std::size_t attempts_per_mirror = 2;

/// Retry runs one pass, one try per mirror
/// (src/modules/links/docs/Url_Replacement.md §2.4).
inline constexpr std::size_t retry_attempts_per_mirror = 1;

/// The view name in a Retry button's custom_id; the argument is our
/// message's id, so the button still works after a restart.
inline constexpr std::string_view url_retry_view = "urlretry";

// --------------------------------------------------------------------------
// What the tracker asks for
// --------------------------------------------------------------------------

/// Rewrite our replacement message.
struct edit_replacement {
    dpp::snowflake channel_id;
    dpp::snowflake message_id;
    std::string content;

    /// The failure note: our own previews off, and a Retry button.
    bool failed = false;
};

/// Turn the original message's previews off, or back on.
struct set_original_embeds {
    dpp::snowflake channel_id;
    dpp::snowflake message_id;
    bool suppressed = true;
};

using embed_action = std::variant<edit_replacement, set_original_embeds>;

/// The message an `edit_replacement` becomes, Retry button included.
[[nodiscard]] auto build_edit(const edit_replacement& edit) -> dpp::message;

// --------------------------------------------------------------------------
// Rendering
// --------------------------------------------------------------------------

enum class link_progress : std::uint8_t { waiting, embedded, failed };

/// One link being tried.
struct watched_link {
    planned_link link;

    /// Counts every try, both of each mirror's; the mirror is
    /// `attempt / attempts_per_mirror`.
    std::size_t attempt = 0;
    link_progress progress = link_progress::waiting;
};

/// The URL `link` is on at this attempt.
[[nodiscard]] auto current_url(const watched_link& link, std::size_t per_mirror) -> std::string;

/// Our message: one line per link in the server's `format`, spoilered where
/// the original was (src/modules/links/docs/Url_Replacement.md §2.2). The
/// default is `🔗 [_](link)`, whose underscore is the whole visible text, so
/// that the preview, not the link, is the thing people see.
[[nodiscard]] auto render_replacement(std::span<const watched_link> links, std::size_t per_mirror,
                                      std::string_view format = default_replacement_format) -> std::string;

/// The note left when nothing embedded
/// (src/modules/links/docs/Url_Replacement.md §2.4). It names the mirrors that were
/// tried, which is the first thing anybody asks.
[[nodiscard]] auto render_failure(std::span<const planned_link> links) -> std::string;

/// Which links a set of previews covers, by index.
///
/// A preview is matched to a link by path first, on any host, since mirrors
/// usually report the original site as their URL. Previews left over are then
/// given to the remaining links in order, which is the order Discord builds
/// them in. With one link, which is nearly always, any preview at all counts.
[[nodiscard]] auto embedded_links(std::span<const watched_link> links, std::span<const std::string> embed_urls) -> std::vector<bool>;

// --------------------------------------------------------------------------
// The tracker
// --------------------------------------------------------------------------

/// What to start watching.
struct watch_request {
    dpp::snowflake guild_id;
    dpp::snowflake channel_id;

    /// Ours.
    dpp::snowflake message_id;

    /// The message the links came from, in the same channel.
    dpp::snowflake original_message_id;

    std::vector<planned_link> links;
    std::size_t per_mirror = attempts_per_mirror;

    /// A Retry, which has to put the original's previews back off if it
    /// succeeds, since the failure turned them on.
    bool retry = false;

    /// The format the message is written in, which the next try's edit keeps
    /// to (links/replacement_format.hpp).
    std::string format = std::string(default_replacement_format);
};

/// Follows replacement messages until each link has a preview or has run out
/// of mirrors (src/modules/links/docs/Url_Replacement.md §3.3).
///
/// Event-driven rather than polled: a preview arriving on `on_embeds`
/// settles a link immediately, and `tick` only moves on links whose time is
/// up. The Java bot fetched the message five seconds later and compared a
/// count, so a slow network looked exactly like a failure.
///
/// Every method returns what should be done rather than doing it, and is
/// safe to call from DPP's event threads.
class embed_tracker {
public:
    embed_tracker(replacement_store& store, ports::clock& clock, std::chrono::milliseconds timeout = embed_timeout);

    /// Starts on a message that was just posted or retried. `embed_urls` is
    /// whatever previews it already had, which Discord sometimes includes in
    /// the reply to the post itself.
    auto watch(watch_request request, std::span<const std::string> embed_urls = {}) -> std::vector<embed_action>;

    /// A message's previews changed. Messages nobody is watching yet are
    /// remembered briefly: the update can overtake the reply to the post that
    /// created the message, and would otherwise be lost.
    auto on_embeds(dpp::snowflake message_id, std::span<const std::string> embed_urls) -> std::vector<embed_action>;

    /// Moves every link whose time is up to its next attempt.
    auto tick() -> std::vector<embed_action>;

    /// Ends a watch at once on the previews a message has now, trying nothing
    /// further: any preview makes it working, none makes it failed, with the
    /// note and Retry. For a replacement whose watch was lost to a restart,
    /// where starting over would edit a message that may have sat there for
    /// hours.
    auto settle(watch_request request, std::span<const std::string> embed_urls) -> std::vector<embed_action>;

    /// Our message was deleted; there is nothing left to edit.
    auto forget(dpp::snowflake message_id) -> void;

    [[nodiscard]] auto watching(dpp::snowflake message_id) const -> bool;

private:
    struct watch_state {
        watch_request request;
        std::vector<watched_link> links;
        std::chrono::steady_clock::time_point deadline;
    };

    struct early_update {
        std::vector<std::string> embed_urls;
        std::chrono::steady_clock::time_point seen;
    };

    /// Marks what `embed_urls` covers. True when nothing is left waiting.
    static auto absorb(watch_state& state, std::span<const std::string> embed_urls) -> bool;

    /// The end of a watch: records the outcome and says what to change.
    auto finish(const watch_state& state) -> std::vector<embed_action>;

    auto prune_early(std::chrono::steady_clock::time_point now) -> void;

    replacement_store* store_;
    ports::clock* clock_;
    std::chrono::milliseconds timeout_;

    mutable std::mutex mutex_;
    std::map<dpp::snowflake, watch_state> watches_;
    std::map<dpp::snowflake, early_update> early_;
};

} // namespace latibot::events
