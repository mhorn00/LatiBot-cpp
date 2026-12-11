#pragma once

#include "core/commands/registry.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace latibot::config {
struct bootstrap;
}

namespace latibot::minecraft {

class minecraft_server;

/// Completions for what's being typed: those of `names` that start with it,
/// then those that contain it, at most 25.
[[nodiscard]] auto name_choices(const std::vector<std::string>& names, std::string_view typed) -> std::vector<std::string>;

/// `/mc`, for anybody in a trusted server: the server's status, linking
/// Minecraft accounts, and watching for friends
/// (src/modules/minecraft/docs/Minecraft.md §3.1).
class mc_command final : public commands::command {
public:
    mc_command(minecraft_server& server, const config::bootstrap& trust);

    [[nodiscard]] auto info() const -> const commands::command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;
    auto autocomplete(const dpp::autocomplete_t& event) const -> void override;

private:
    commands::command_info info_;
    minecraft_server* server_;
    const config::bootstrap* trust_;
};

/// `/mcadmin`, for a trusted server's administrators: starting and stopping
/// the server, its console, moderation, settings, and where its feed goes
/// (src/modules/minecraft/docs/Minecraft.md §3.2).
class mcadmin_command final : public commands::command {
public:
    mcadmin_command(minecraft_server& server, const config::bootstrap& trust);

    [[nodiscard]] auto info() const -> const commands::command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;
    auto autocomplete(const dpp::autocomplete_t& event) const -> void override;

private:
    commands::command_info info_;
    minecraft_server* server_;
    const config::bootstrap* trust_;
};

} // namespace latibot::minecraft
