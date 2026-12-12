#pragma once

#include "core/util/process.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace latibot::imagegen {

// The laptop's GPU switch, through an SSH forced command, bot_gpu.ps1
// (src/modules/imagegen/docs/Image_Generation.md §7). The GPU serves either
// the LLM gateway or ComfyUI; `on` gives it to ComfyUI for some hours, after
// which it goes back by itself.

/// What `status`, `on` and `off` print, one JSON line.
struct gpu_status {
    /// "image" while ComfyUI has the GPU, "normal" otherwise.
    std::string mode{};
    /// When image mode goes back to normal by itself.
    std::optional<std::chrono::sys_seconds> until{};
    /// "running" or "stopped".
    std::string comfy{};
    int queue = 0;
    /// Who turned image mode on: "bot" or "owner"; empty when it is off.
    std::string by{};
};

[[nodiscard]] auto read_gpu_status(std::string_view line) -> std::optional<gpu_status>;

/// An ISO-8601 time with its offset, `2026-12-12T18:00:00+01:00` or with a
/// Z, fractions of a second ignored.
[[nodiscard]] auto read_iso_time(std::string_view text) -> std::optional<std::chrono::sys_seconds>;

/// What running the switch came to.
struct gpu_outcome {
    enum class kind : std::uint8_t {
        done,
        /// Exit 2: the script refused the command, which means the bot's and
        /// the script's versions disagree.
        refused,
        /// Exit 3: `off` while images are being made.
        busy,
        /// Exit 4: `off` while the owner's own window is open.
        owner_window,
        /// Exit 255: ssh itself failed, to connect or over the host key.
        unreachable,
        /// Exit 1, anything else, or a status line the bot can't read.
        failed,
        timed_out,
    };

    kind what = kind::failed;
    /// For `done`.
    std::optional<gpu_status> status{};
    /// What it wrote on stderr.
    std::string detail{};
};

[[nodiscard]] auto read_gpu_outcome(const util::run_result& ran) -> gpu_outcome;

/// How the switch is asked: `status`, `on <hours>` or `off`.
[[nodiscard]] auto gpu_action_on(int hours) -> std::string;

/// One line for Discord: "image mode until <t:…:t>, which the bot turned on;
/// ComfyUI is running".
[[nodiscard]] auto describe_gpu(const gpu_status& status) -> std::string;

/// What to tell somebody of an outcome that isn't `done`.
[[nodiscard]] auto describe_gpu_problem(const gpu_outcome& outcome) -> std::string;

} // namespace latibot::imagegen
