#pragma once

#include "core/config/section.hpp"

#include <filesystem>
#include <string>

namespace latibot::minecraft {

/// The "minecraft" section of config.json (src/modules/minecraft/docs/Minecraft.md §6).
struct minecraft_config {
    /// What the server is called in Discord, and the end of its environment
    /// variables' names: MINECRAFT_SECRET_<NAME>, MINECRAFT_RCON_PASSWORD_<NAME>.
    std::string name = "main";

    /// The management server: `wss://host:port`, or `ws://` without TLS.
    /// Empty: the module is idle, and its commands say so.
    std::string management_url;

    /// A PEM certificate to trust for `wss://`, such as the server's own
    /// self-signed one. Empty: the system's certificate authorities.
    std::filesystem::path management_certificate;

    /// RCON's `host:port`. Empty: no console commands from Discord.
    std::string rcon_address;

    /// The program, and its arguments, that start, stop and restart the
    /// server, with `{action}` where start, stop, restart or status goes.
    /// Split on spaces, never through a shell. Empty: no starting from Discord.
    std::string control_command;
};

/// Its keys (docs/modules/Module_Plan_Final.md §8.2).
[[nodiscard]] inline auto minecraft_section() -> const config::section<minecraft_config>& {
    static const config::section<minecraft_config> table{
        "minecraft",
        {
            config::key("name", &minecraft_config::name,
                        "What the server is called, and the end of MINECRAFT_SECRET_<NAME> and MINECRAFT_RCON_PASSWORD_<NAME>."),
            config::key("management_url", &minecraft_config::management_url,
                        "The management server, wss://host:port. Empty: the module is idle."),
            config::key("management_certificate", &minecraft_config::management_certificate,
                        "A PEM certificate to trust for wss://. Empty: the system's."),
            config::key("rcon_address", &minecraft_config::rcon_address, "RCON's host:port. Empty: no console commands."),
            config::key("control_command", &minecraft_config::control_command,
                        "The command that starts, stops and restarts the server, with {action}. Empty: no starting."),
        }};
    return table;
}

} // namespace latibot::minecraft
