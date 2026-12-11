#include "minecraft/module.hpp"

#include "accounts.hpp"
#include "core/capabilities/emoji_catalog.hpp"
#include "core/commands/registry.hpp"
#include "core/modules/capability_registry.hpp"
#include "core/modules/host.hpp"
#include "core/util/env.hpp"
#include "core/util/log.hpp"
#include "core/util/text.hpp"
#include "minecraft_command.hpp"
#include "minecraft_config.hpp"
#include "server.hpp"
#include "websocket_transport.hpp"

#include <dpp/dpp.h>

#include <atomic>
#include <cctype>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace latibot::minecraft {
namespace {

constexpr std::string_view module_name = "minecraft";

/// How often calls that took too long are ended.
constexpr std::chrono::seconds sweep_interval{5};
/// How often the state is read again, and the live status messages edited.
constexpr std::chrono::seconds refresh_interval{60};

/// `MINECRAFT_<what>_<NAME>`: the server's name in capitals, anything but
/// letters and digits made an underscore.
auto env_name(std::string_view what, std::string_view server) -> std::string {
    std::string name = std::format("MINECRAFT_{}_", what);
    for (const char each : server) {
        name.push_back(
            std::isalnum(static_cast<unsigned char>(each)) != 0 ? static_cast<char>(std::toupper(static_cast<unsigned char>(each))) : '_');
    }
    return name;
}

auto read_env(const std::string& name) -> std::string {
    return util::env_var(name.c_str()).value_or("");
}

auto read_file(const std::filesystem::path& path) -> std::optional<std::string> {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/// What someone wrote in a bridged channel, as the game should read it:
/// mentions as names, and a word for what can't be shown.
auto game_text(const dpp::message& said) -> std::string {
    std::string text = said.content;
    for (const auto& [user, member] : said.mentions) {
        std::string shown = member.get_nickname();
        if (shown.empty()) shown = user.global_name.empty() ? user.username : user.global_name;
        for (const std::string& form : {std::format("<@{}>", user.id.str()), std::format("<@!{}>", user.id.str())}) {
            for (std::size_t found = text.find(form); found != std::string::npos; found = text.find(form)) {
                text.replace(found, form.size(), "@" + shown);
            }
        }
    }
    if (!said.attachments.empty()) text += text.empty() ? "[an attachment]" : " [an attachment]";
    if (text.empty() && !said.stickers.empty()) text = "[a sticker]";
    return text;
}

class minecraft_module final : public modules::module {
public:
    explicit minecraft_module(modules::host& bot)
        : config_(minecraft_section().read(bot.section(module_name))),
          accounts_(bot.database()),
          watches_(bot.database()),
          server_(bot, config_, read_env(env_name("SECRET", config_.name)), read_env(env_name("RCON_PASSWORD", config_.name)), accounts_,
                  watches_) {}

    minecraft_module(const minecraft_module&) = delete;
    auto operator=(const minecraft_module&) -> minecraft_module& = delete;
    minecraft_module(minecraft_module&&) = delete;
    auto operator=(minecraft_module&&) -> minecraft_module& = delete;

    /// Nothing is sent once the connection starts closing: calls failed as
    /// the server goes may try another.
    ~minecraft_module() override {
        server_.use(nullptr);
        transport_.reset();
    }

    [[nodiscard]] auto name() const -> std::string_view override { return module_name; }
    [[nodiscard]] auto schema() const -> std::span<const db::migration> override { return minecraft_schema(); }

    auto start(modules::host& bot) -> void override {
        bot.slash_commands().add(std::make_unique<mc_command>(server_, bot.bootstrap()));
        bot.slash_commands().add(std::make_unique<mcadmin_command>(server_, bot.bootstrap()));

        // Emotes in chat, from the bot's copies when linkstats is built in.
        if (const auto* emojis = bot.capabilities().find<capabilities::emoji_catalog>()) {
            server_.find_emote = [emojis](std::string_view name) { return emojis->find(name); };
        }

        server_.direct_message = [&bot](dpp::snowflake user, std::string text) {
            dpp::message message(text);
            message.set_allowed_mentions();
            bot.cluster().direct_message_create(user, message, [user](const dpp::confirmation_callback_t& done) {
                if (done.is_error()) util::log().info("couldn't DM {} about the Minecraft server: {}", user, done.get_error().message);
            });
        };

        bot.every(sweep_interval, "the Minecraft call sweep", [this] { server_.sweep(); });
        bot.every(refresh_interval, "the Minecraft refresh",
                  [this, &bot] { bot.detach(server_.refresh(), "refreshing the Minecraft state"); });

        bot.listen(bot.cluster().on_message_create, "minecraft: the chat bridge", [this](const dpp::message_create_t& event) {
            const dpp::message& said = event.msg;
            if (said.author.is_bot() || !said.webhook_id.empty() || said.guild_id.empty()) return;
            if (!server_.bridged(said.guild_id, said.channel_id)) return;
            const std::string text = game_text(said);
            if (util::is_blank(text)) return;
            std::string author = said.member.get_nickname();
            if (author.empty()) author = said.author.global_name.empty() ? said.author.username : said.author.global_name;
            server_.relay_to_game(std::move(author), text);
        });

        // Once Discord is there to hear what it says. Nothing to connect to
        // without a server in the config.
        bot.listen(bot.cluster().on_ready, "minecraft: connecting to the server", [this](const dpp::ready_t& /*event*/) {
            if (transport_ && !connecting_.exchange(true)) transport_->start();
        });

        if (config_.management_url.empty()) {
            util::log().info("no minecraft.management_url in config.json: /mc and /mcadmin will say there's no server");
            return;
        }
        const std::string secret = read_env(env_name("SECRET", config_.name));
        if (secret.empty()) {
            util::log().warn("{} isn't set, so the Minecraft management server can't be reached", env_name("SECRET", config_.name));
            return;
        }
        bot.secret(secret);
        if (const std::string password = read_env(env_name("RCON_PASSWORD", config_.name)); !password.empty()) bot.secret(password);

        std::string certificate;
        if (!config_.management_certificate.empty()) {
            const auto read = read_file(config_.management_certificate);
            if (!read) {
                util::log().warn("can't read minecraft.management_certificate, {}, so the Minecraft server can't be reached",
                                 config_.management_certificate.string());
                return;
            }
            certificate = *read;
        }

        transport_ = std::make_unique<websocket_transport>(
            websocket_transport::options{.url = config_.management_url, .secret = secret, .certificate_pem = std::move(certificate)},
            [this](std::string_view text) { server_.on_text(text); },
            [this](bool open) {
                if (open) {
                    server_.on_open();
                } else {
                    server_.on_closed();
                }
            });
        server_.use(transport_.get());
    }

private:
    minecraft_config config_;
    account_store accounts_;
    watch_store watches_;
    minecraft_server server_;
    std::atomic<bool> connecting_{false};
    /// Last, so the connection closes before the server it reports to goes.
    std::unique_ptr<websocket_transport> transport_;
};

} // namespace

auto make_module(modules::host& bot) -> std::unique_ptr<modules::module> {
    return std::make_unique<minecraft_module>(bot);
}

auto config_defaults() -> nlohmann::ordered_json {
    return minecraft_section().defaults();
}

} // namespace latibot::minecraft
