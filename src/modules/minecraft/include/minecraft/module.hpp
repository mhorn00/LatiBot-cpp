#pragma once

#include "core/modules/module.hpp"

#include <dpp/json.h>

#include <memory>

namespace latibot::modules {
class host;
}

namespace latibot::minecraft {

/// The minecraft module (README.md, src/modules/minecraft/docs/Minecraft.md):
/// `/mc` and `/mcadmin`, and a feed of what happens on a Minecraft server,
/// through its management protocol, RCON, and a command that starts it.
[[nodiscard]] auto make_module(modules::host& bot) -> std::unique_ptr<modules::module>;

/// Its config.json section at its defaults.
[[nodiscard]] auto config_defaults() -> nlohmann::ordered_json;

} // namespace latibot::minecraft
