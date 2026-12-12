#pragma once

#include "service.hpp"
#include "store.hpp"

#include "core/commands/registry.hpp"
#include "core/ui/paginator.hpp"

#include <dpp/appcommand.h>
#include <dpp/coro/task.h>
#include <dpp/dispatcher.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace latibot::config {
struct bootstrap;
class guild_settings;
} // namespace latibot::config

namespace latibot::ports {
class clock;
class discord_gateway;
} // namespace latibot::ports

namespace latibot::imagegen {

/// The per-server setting that lets /imagine be used there; off until an
/// admin turns it on.
inline constexpr std::string_view enabled_setting = "imagegen_enabled";

/// Hands a coroutine to the bot to run to its end.
using detacher = std::function<void(dpp::task<void>, std::string)>;

/// What the commands and buttons share.
struct imagegen_parts {
    image_service* service = nullptr;
    job_store* jobs = nullptr;
    block_store* blocks = nullptr;
    cap_store* caps = nullptr;
    config::guild_settings* settings = nullptr;
    ports::clock* clock = nullptr;
    ports::discord_gateway* gateway = nullptr;
    const config::bootstrap* bootstrap = nullptr;
    detacher detach{};
};

/// A seed as typed: digits only, that fit in 64 bits. Nothing otherwise.
[[nodiscard]] auto parse_seed(std::string_view typed) -> std::optional<std::string>;

/// `/imagine prompt model shape seed`: anybody makes an image
/// (src/modules/imagegen/docs/Image_Generation.md §2.1).
class imagine_command final : public commands::command {
public:
    explicit imagine_command(imagegen_parts parts);

    [[nodiscard]] auto info() const -> const commands::command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;
    auto autocomplete(const dpp::autocomplete_t& event) const -> void override;

private:
    commands::command_info info_;
    imagegen_parts parts_;
};

/// `/gallery [user]`: the images made in this server (§2.2).
class gallery_command final : public commands::command {
public:
    explicit gallery_command(imagegen_parts parts);

    [[nodiscard]] auto info() const -> const commands::command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;

private:
    commands::command_info info_;
    imagegen_parts parts_;
};

/// `/imagegen enable | disable | status | blacklist … | caps … | gpu …`:
/// the admins' (§2.3).
class imagegen_command final : public commands::command {
public:
    explicit imagegen_command(imagegen_parts parts);

    [[nodiscard]] auto info() const -> const commands::command_info& override { return info_; }
    [[nodiscard]] auto build(const std::string& name, dpp::snowflake application_id) const -> dpp::slashcommand override;
    auto execute(const dpp::slashcommand_t& event) -> dpp::task<void> override;

private:
    auto status(const dpp::slashcommand_t& event) -> dpp::task<void>;
    auto blacklist(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;
    auto set_caps(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;
    auto gpu(const dpp::slashcommand_t& event, std::string_view action) -> dpp::task<void>;

    commands::command_info info_;
    imagegen_parts parts_;
};

/// Every button the module sends: Cancel, Release and Discard, Ask an
/// admin and its Turn it on, and the gallery's pages.
class imagegen_panel {
public:
    explicit imagegen_panel(imagegen_parts parts) : parts_(std::move(parts)) {}

    auto on_component(const dpp::interaction_create_t& event, const ui::page_state& state, const std::string& chosen) -> bool;

private:
    auto ask_admins(dpp::snowflake guild, dpp::snowflake channel, dpp::snowflake user) -> dpp::task<void>;

    imagegen_parts parts_;
};

} // namespace latibot::imagegen
