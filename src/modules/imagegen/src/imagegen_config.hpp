#pragma once

#include "core/config/section.hpp"

#include <string>

namespace latibot::imagegen {

/// The environment variable the laptop's bearer token comes from. Never
/// config.json: it is a secret.
inline constexpr std::string_view token_variable = "COMFY_BOT_TOKEN";

/// The "imagegen" section of config.json (src/modules/imagegen/docs/Image_Generation.md §5).
struct imagegen_config {
    /// The laptop's ComfyUI, `http://host:port`, under which the bot's API is
    /// /t2i/bot/api. Empty: the module is idle, and its commands say so.
    std::string url;

    /// How often a job is asked about while it is being made.
    int poll_seconds = 2;

    /// The program, and its arguments, that switches the laptop's GPU to
    /// images, with `{action}` where `status`, `on <hours>` or `off` goes.
    /// Split on spaces, never through a shell. Empty: no `/imagegen gpu`.
    std::string gpu_command;

    /// How long `/imagegen gpu on` turns image mode on for, when it is not
    /// told.
    int gpu_hours = 1;
};

/// Its keys (docs/modules/Module_Plan_Final.md §8.2).
[[nodiscard]] inline auto imagegen_section() -> const config::section<imagegen_config>& {
    static const config::section<imagegen_config> table{
        "imagegen",
        {
            config::key("url", &imagegen_config::url, "The laptop's ComfyUI, http://host:port. Empty: the module is idle."),
            config::key("poll_seconds", &imagegen_config::poll_seconds, "How often a job being made is asked about, in seconds.",
                        config::range{.lowest = 1, .highest = 30}),
            config::key("gpu_command", &imagegen_config::gpu_command,
                        "The command that switches the laptop's GPU to images, with {action}. Empty: no /imagegen gpu."),
            config::key("gpu_hours", &imagegen_config::gpu_hours, "How long /imagegen gpu on lasts when not told, in hours.",
                        config::range{.lowest = 1, .highest = 8}),
        }};
    return table;
}

} // namespace latibot::imagegen
