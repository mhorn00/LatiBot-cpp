#pragma once

#include "api.hpp"
#include "store.hpp"

#include <dpp/message.h>

#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::imagegen {

// What the module says (src/modules/imagegen/docs/Image_Generation.md §3).
// Pure, so the tests read it.

/// The views its buttons carry (docs/modules/Module_Plan_Final.md §4.6).
inline constexpr std::string_view cancel_view = "imgcancel";
inline constexpr std::string_view release_view = "imgrelease";
inline constexpr std::string_view discard_view = "imgdiscard";
inline constexpr std::string_view ask_view = "imgask";
inline constexpr std::string_view enable_view = "imgenable";
inline constexpr std::string_view gallery_view = "imggallery";

/// How many images a page of /gallery lists.
inline constexpr std::size_t gallery_per_page = 10;

/// Discord's ceiling on an attachment in a server without boosts.
inline constexpr std::size_t attachment_limit = std::size_t{10} * 1024 * 1024;

/// A model's name as people see it: its label, or its id.
[[nodiscard]] auto model_label(std::span<const model_info> models, std::string_view id) -> std::string;

/// The model `typed` names, by id or label, ignoring case.
[[nodiscard]] auto find_model(std::span<const model_info> models, std::string_view typed) -> const model_info*;

/// "making it: 40%", "queued, 2 ahead", "checking the prompt": where a job
/// is, for its /imagine reply.
[[nodiscard]] auto describe_progress(std::string_view state, int queue_position, int percent) -> std::string;

/// The /imagine reply while it is being made, with its Cancel button.
[[nodiscard]] auto progress_message(const image_job& job, std::string_view model, std::string_view progress) -> dpp::message;

/// The finished image's text: the prompt as they wrote it, the model, the
/// shape and seed, and whether the filter changed anything.
[[nodiscard]] auto result_text(const image_job& job, std::string_view model, bool adjusted) -> std::string;

/// Why a job failed, by the laptop's code.
[[nodiscard]] auto describe_job_error(std::string_view code) -> std::string;

/// Why a call to the laptop came to nothing.
[[nodiscard]] auto describe_failure(const api_failure& failure) -> std::string;

/// What the laptop being off is called.
inline constexpr std::string_view offline_text = "image gen is offline right now: the laptop's GPU is busy with something else";

/// Why somebody may not ask for another now.
[[nodiscard]] auto describe_over_cap(const over_cap& over) -> std::string;

/// A server's or a person's caps, for /imagegen caps show.
[[nodiscard]] auto describe_caps(const caps& limits) -> std::string;

/// One page of /gallery.
[[nodiscard]] auto render_gallery(std::span<const image_job> jobs, std::span<const model_info> models, std::optional<dpp::snowflake> person,
                                  int page) -> dpp::message;

/// A link to a message, for /gallery to jump to.
[[nodiscard]] auto message_link(dpp::snowflake guild_id, dpp::snowflake channel_id, dpp::snowflake message_id) -> std::string;

/// A button carrying `view` and `argument`.
[[nodiscard]] auto button(std::string_view view, std::string_view argument, std::string_view label, dpp::component_style style)
    -> dpp::component;

/// The admins' DM about a held image, with Release and Discard.
[[nodiscard]] auto held_note(const image_job& job, std::string_view model) -> dpp::message;

/// The same once somebody answered it: "released by …", without buttons.
[[nodiscard]] auto answered_note(const image_job& job, std::string_view model, std::string_view outcome) -> dpp::message;

/// The admins' DM asking for image gen to be turned on, with its button.
[[nodiscard]] auto ask_note(dpp::snowflake user, std::string_view server, dpp::snowflake channel, int hours) -> dpp::message;

} // namespace latibot::imagegen
