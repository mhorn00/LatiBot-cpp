#include "imagegen/module.hpp"

#include "api.hpp"
#include "commands.hpp"
#include "imagegen_config.hpp"
#include "render.hpp"
#include "service.hpp"
#include "store.hpp"

#include "core/commands/registry.hpp"
#include "core/config/bootstrap.hpp"
#include "core/db/migrations.hpp"
#include "core/modules/host.hpp"
#include "core/ui/panel_routes.hpp"
#include "core/util/env.hpp"
#include "core/util/log.hpp"

#include <dpp/dpp.h>

#include <memory>
#include <string>
#include <string_view>

namespace latibot::imagegen {
namespace {

constexpr std::string_view module_name = "imagegen";

/// How often held images are asked after, for a release from the laptop.
constexpr std::chrono::seconds held_check_interval{60};
/// How long after starting the jobs that were being made are followed again.
constexpr std::chrono::seconds resume_delay{15};

auto read_token() -> std::string {
    return util::env_var(std::string(token_variable).c_str()).value_or("");
}

class imagegen_module final : public modules::module {
public:
    explicit imagegen_module(modules::host& bot)
        : config_(imagegen_section().read(bot.section(module_name))),
          token_(read_token()),
          api_(bot.http(), config_.url, token_),
          jobs_(bot.database()),
          blocks_(bot.database()),
          caps_(bot.database()),
          nsfw_(bot.database()),
          service_(config_, api_, jobs_, bot.gateway(), bot.clock()),
          panel_(parts(bot)) {}

    imagegen_module(const imagegen_module&) = delete;
    auto operator=(const imagegen_module&) -> imagegen_module& = delete;
    imagegen_module(imagegen_module&&) = delete;
    auto operator=(imagegen_module&&) -> imagegen_module& = delete;
    ~imagegen_module() override = default;

    [[nodiscard]] auto name() const -> std::string_view override { return module_name; }
    [[nodiscard]] auto schema() const -> std::span<const db::migration> override { return imagegen_steps(); }

    auto start(modules::host& bot) -> void override {
        service_.admins = bot.bootstrap().trusted_users;
        dpp::cluster* cluster = &bot.cluster();
        service_.sleep = [cluster](std::chrono::seconds wait) -> dpp::task<void> {
            co_await cluster->co_sleep(static_cast<std::uint64_t>(wait.count()));
        };
        service_.direct_message = [cluster](dpp::snowflake user, dpp::message message) -> dpp::task<ports::result<dpp::message>> {
            const auto sent = co_await cluster->co_direct_message_create(user, message);
            if (sent.is_error()) co_return std::unexpected(ports::api_error{.http_status = 0, .message = sent.get_error().message});
            co_return std::get<dpp::message>(sent.value);
        };

        bot.slash_commands().add(std::make_unique<imagine_command>(parts(bot)));
        bot.slash_commands().add(std::make_unique<gallery_command>(parts(bot)));
        bot.slash_commands().add(std::make_unique<imagegen_command>(parts(bot)));
        bot.panels().add(panel_, {cancel_view, release_view, discard_view, ask_view, enable_view, gallery_view}, module_name);

        // Images that finish late, or that an admin releases, are posted in
        // the channel rather than as a command's answer.
        bot.permission(dpp::p_send_messages | dpp::p_attach_files, "posting images that finish late, or that an admin released");

        bot.every(held_check_interval, "the held image check", [this, &bot] {
            if (api_.configured()) bot.detach(service_.check_held(), "asking after held images");
        });
        bot.after(resume_delay, "following images again", [this, &bot] {
            service_.resume([&bot](dpp::task<void> work, std::string what) { bot.detach(std::move(work), std::move(what)); });
        });

        if (config_.url.empty()) {
            util::log().info("no imagegen.url in config.json: /imagine will say image gen isn't set up");
            return;
        }
        if (token_.empty()) {
            util::log().warn("{} isn't set, so the laptop can't be asked for images", token_variable);
            return;
        }
        bot.secret(token_);
    }

private:
    auto parts(modules::host& bot) -> imagegen_parts {
        return {.service = &service_,
                .jobs = &jobs_,
                .blocks = &blocks_,
                .caps = &caps_,
                .nsfw = &nsfw_,
                .settings = &bot.settings(),
                .clock = &bot.clock(),
                .gateway = &bot.gateway(),
                .bootstrap = &bot.bootstrap(),
                .detach = [&bot](dpp::task<void> work, std::string what) { bot.detach(std::move(work), std::move(what)); }};
    }

    imagegen_config config_;
    std::string token_;
    laptop_api api_;
    job_store jobs_;
    block_store blocks_;
    cap_store caps_;
    nsfw_store nsfw_;
    image_service service_;
    imagegen_panel panel_;
};

} // namespace

auto make_module(modules::host& bot) -> std::unique_ptr<modules::module> {
    return std::make_unique<imagegen_module>(bot);
}

auto config_defaults() -> nlohmann::ordered_json {
    return imagegen_section().defaults();
}

} // namespace latibot::imagegen
