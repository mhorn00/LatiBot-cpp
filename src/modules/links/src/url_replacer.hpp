#pragma once

#include "core/events/message_pipeline.hpp"
#include "embed_watch.hpp"
#include "links/replacements.hpp"
#include "links/url_rules.hpp"

#include <dpp/coro/task.h>

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

namespace latibot::ports {
class clock;
class discord_gateway;
} // namespace latibot::ports

namespace latibot::events {

/// Post working previews for links a URL rule covers
/// (src/modules/links/docs/Url_Replacement.md §3.2).
///
/// Carrying this out takes several calls and then some waiting, which is why
/// it is an action of its own rather than a `send_message`: what gets posted
/// next depends on whether Discord manages to embed the first attempt. It is
/// links' own, made a background task by `carried_out_by`.
struct replace_links {
    dpp::snowflake guild_id;
    dpp::snowflake channel_id;

    /// The message the links were in, whose own previews get turned off.
    dpp::snowflake message_id;

    /// Who posted them, which is who the reaction statistics credit.
    dpp::snowflake author_id;

    std::vector<planned_link> links;

    /// The guild's replacement format when the message arrived
    /// (links/replacement_format.hpp).
    std::string format = std::string(default_replacement_format);
};

/// Discord's limit on a message's text. A replacement that would pass it
/// loses links from the end until it fits, rather than failing outright.
inline constexpr std::size_t message_length_limit = 2000;

/// The URL replacement stage (src/modules/links/docs/Url_Replacement.md §3.2).
///
/// Does nothing in a guild that has not turned replacement on. Does not
/// consume the message: "420" and a link in one message get the joke and the
/// preview both, which the Java bot's early returns got wrong.
class url_replacer {
public:
    explicit url_replacer(const url_rule_store& rules) : rules_(&rules) {}

    auto operator()(const incoming_message& message) const -> own_stage_result<replace_links>;

private:
    const url_rule_store* rules_;
};

/// Posts a replacement, turns the original's previews off, and starts
/// watching for ours (src/modules/links/docs/Url_Replacement.md §3.2, §3.3).
///
/// Posting comes first: if it fails, the original keeps its preview, which is
/// better than a message with none. The replacement is a plain message rather
/// than a reply, with notifications suppressed and nobody mentioned.
auto post_replacement(ports::discord_gateway& discord, replacement_store& replacements, embed_tracker& tracker, ports::clock& clock,
                      replace_links request) -> dpp::task<void>;

/// Does what the tracker decided. Failures are logged and otherwise
/// ignored: a preview that could not be switched is not worth more than that.
auto carry_out_embed_actions(ports::discord_gateway& discord, std::vector<embed_action> actions) -> dpp::task<void>;

/// Settles one guild's replacements the last run was still watching when it
/// stopped.
///
/// A watch lives only in memory, so a restart during one left its
/// replacement `pending` or `retrying` for ever: no Retry button, and the
/// original's preview still off whether or not ours ever appeared. Each is
/// fetched and ended on the previews it has now, as the tracker would have
/// ended it, and the actions are carried out. One whose message cannot be
/// reached any more (403, 404) is marked failed, so it is not asked about
/// again; any other error leaves it for the next start.
auto settle_stranded(ports::discord_gateway& discord, replacement_store& replacements, const url_rule_store& rules, embed_tracker& tracker,
                     std::vector<replacement_record> stranded) -> dpp::task<void>;

/// What pressing Retry does, decided.
struct retry_plan {
    /// For the tracker, once the first attempt is posted.
    watch_request request;

    /// The first attempt: the replacement back in place of the note, its
    /// previews on, the button gone.
    edit_replacement first;
};

/// Works out a Retry, or why there is nothing to retry.
///
/// Mirrors come from the rule as it is now, not as it was: a rule fixed
/// since the failure is exactly why somebody presses Retry. A link whose rule
/// has since been removed is dropped, and nothing is retried in a guild that
/// has since turned replacement off.
[[nodiscard]] auto plan_retry(const replacement_store& replacements, const url_rule_store& rules, dpp::snowflake message_id,
                              dpp::snowflake guild_id) -> std::variant<retry_plan, std::string>;

} // namespace latibot::events
