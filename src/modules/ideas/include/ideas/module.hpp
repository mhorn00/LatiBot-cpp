#pragma once

#include "core/modules/module.hpp"

#include <memory>

namespace latibot::modules {
class host;
}

namespace latibot::ideas {

/// The ideas module (README.md, src/modules/ideas/docs/Ideas.md): `/idea`,
/// for anybody to suggest something for the bot, and `/ideas`, for the admins
/// to read and sort what was suggested.
[[nodiscard]] auto make_module(modules::host& bot) -> std::unique_ptr<modules::module>;

} // namespace latibot::ideas
