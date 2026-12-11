#include "events.hpp"

#include "core/util/text.hpp"

#include <algorithm>
#include <cmath>

namespace latibot::minecraft {
namespace {

constexpr std::string_view notification_prefix = "minecraft:notification/";
constexpr std::string_view lati_notification_prefix = "lati-core:notification/";

auto text_of(const nlohmann::json& object, std::string_view key) -> std::string {
    if (!object.is_object()) return {};
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string{};
}

auto player_param(const nlohmann::json& params, std::string_view name) -> std::optional<player> {
    const nlohmann::json* value = notification_param(params, name);
    return value == nullptr ? std::nullopt : parse_player(*value);
}

auto decode_vanilla(std::string_view path, const nlohmann::json& params) -> std::optional<server_event> {
    using namespace server_events;
    if (path == "server/started") return started{};
    if (path == "server/stopping") return stopping{};
    if (path == "server/status") {
        const nlohmann::json* state = notification_param(params, "status");
        if (state == nullptr) return std::nullopt;
        return parse_status(*state);
    }
    if (path == "players/joined" || path == "players/left") {
        auto who = player_param(params, "player");
        if (!who) return std::nullopt;
        if (path == "players/joined") return joined{std::move(*who)};
        return left{std::move(*who)};
    }
    if (path == "world/upgrade_started") return upgrade_started{};
    if (path == "world/upgrade_finished") return upgrade_finished{};
    if (path == "world/upgrade_progress") {
        const nlohmann::json* progress = notification_param(params, "progress");
        if (progress == nullptr || !progress->is_number()) return std::nullopt;
        return upgrade_progress{.done = std::clamp(progress->get<double>(), 0.0, 1.0)};
    }
    if (path == "world/upgrade_failed") {
        const nlohmann::json* reason = notification_param(params, "reason");
        return upgrade_failed{.reason = reason != nullptr && reason->is_string() ? reason->get<std::string>() : std::string{}};
    }
    if (path == "gamerules/updated") {
        const nlohmann::json* rule = notification_param(params, "gamerule");
        if (rule == nullptr || !rule->is_object() || !rule->contains("key")) return std::nullopt;
        return gamerule_changed{.key = text_of(*rule, "key"), .value = rule->value("value", nlohmann::json())};
    }
    return std::nullopt;
}

auto decode_lati_core(std::string_view path, const nlohmann::json& params) -> std::optional<server_event> {
    using namespace server_events;
    if (path == "players/chat") {
        const nlohmann::json* said = notification_param(params, "chat");
        if (said == nullptr) return std::nullopt;
        auto who = parse_player(said->value("player", nlohmann::json()));
        if (!who) return std::nullopt;
        return chat{.who = std::move(*who), .text = text_of(*said, "text"), .emote = text_of(*said, "kind") == "emote"};
    }
    if (path == "players/died") {
        const nlohmann::json* death = notification_param(params, "death");
        if (death == nullptr) return std::nullopt;
        auto who = parse_player(death->value("player", nlohmann::json()));
        if (!who) return std::nullopt;
        return died{.who = std::move(*who), .message = text_of(*death, "message")};
    }
    if (path == "players/advancement") {
        const nlohmann::json* made = notification_param(params, "advancement");
        if (made == nullptr) return std::nullopt;
        auto who = parse_player(made->value("player", nlohmann::json()));
        if (!who) return std::nullopt;
        return advancement{.who = std::move(*who),
                           .title = text_of(*made, "title"),
                           .description = text_of(*made, "description"),
                           .frame = text_of(*made, "frame")};
    }
    if (path == "server/restart_scheduled") {
        const nlohmann::json* restart = notification_param(params, "restart");
        if (restart == nullptr || !restart->is_object()) return std::nullopt;
        const auto delay = restart->find("delay_seconds");
        return restart_scheduled{.reason = text_of(*restart, "reason"),
                                 .delay_seconds = delay != restart->end() && delay->is_number_integer() ? delay->get<int>() : 0};
    }
    return std::nullopt;
}

} // namespace

auto parse_player(const nlohmann::json& value) -> std::optional<player> {
    if (!value.is_object()) return std::nullopt;
    player found{.id = util::to_lower(text_of(value, "id")), .name = text_of(value, "name")};
    if (found.id.empty() && found.name.empty()) return std::nullopt;
    return found;
}

auto to_json(const player& who) -> nlohmann::json {
    nlohmann::json made = nlohmann::json::object();
    if (!who.id.empty()) made["id"] = who.id;
    if (!who.name.empty()) made["name"] = who.name;
    return made;
}

auto notification_param(const nlohmann::json& params, std::string_view name) -> const nlohmann::json* {
    if (params.is_array()) return params.empty() ? nullptr : &params.front();
    if (params.is_object()) {
        const auto found = params.find(name);
        return found != params.end() ? &*found : &params;
    }
    return nullptr;
}

auto parse_status(const nlohmann::json& value) -> server_events::status {
    server_events::status state;
    if (!value.is_object()) return state;
    state.started = value.value("started", false);
    if (const auto players = value.find("players"); players != value.end() && players->is_array()) {
        for (const nlohmann::json& each : *players) {
            if (auto who = parse_player(each)) state.players.push_back(std::move(*who));
        }
    }
    if (const auto version = value.find("version"); version != value.end() && version->is_object()) {
        state.version = text_of(*version, "name");
    }
    return state;
}

auto decode_notification(std::string_view method, const nlohmann::json& params) -> std::optional<server_event> {
    if (method.starts_with(notification_prefix)) return decode_vanilla(method.substr(notification_prefix.size()), params);
    if (method.starts_with(lati_notification_prefix)) return decode_lati_core(method.substr(lati_notification_prefix.size()), params);
    return std::nullopt;
}

auto discovered_methods(const nlohmann::json& schema) -> std::vector<std::string> {
    std::vector<std::string> names;
    if (!schema.is_object()) return names;
    const auto methods = schema.find("methods");
    if (methods == schema.end() || !methods->is_array()) return names;
    for (const nlohmann::json& each : *methods) {
        if (const std::string name = text_of(each, "name"); !name.empty()) names.push_back(name);
    }
    return names;
}

auto valid_player_name(std::string_view name) -> bool {
    if (name.empty() || name.size() > 16) return false;
    return std::ranges::all_of(name, [](char each) {
        return (each >= 'a' && each <= 'z') || (each >= 'A' && each <= 'Z') || (each >= '0' && each <= '9') || each == '_';
    });
}

} // namespace latibot::minecraft
