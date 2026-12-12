#pragma once

#include "core/modules/module.hpp"

#include <dpp/json.h>

#include <memory>

namespace latibot::modules {
class host;
}

namespace latibot::imagegen {

/// The imagegen module (README.md, src/modules/imagegen/docs/Image_Generation.md):
/// `/imagine`, `/gallery` and `/imagegen`, images made by the owner's
/// ComfyUI on their laptop.
[[nodiscard]] auto make_module(modules::host& bot) -> std::unique_ptr<modules::module>;

/// Its config.json section at its defaults.
[[nodiscard]] auto config_defaults() -> nlohmann::ordered_json;

} // namespace latibot::imagegen
