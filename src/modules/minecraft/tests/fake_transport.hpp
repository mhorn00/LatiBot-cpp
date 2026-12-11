#pragma once

#include "rpc.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace latibot::testing {

/// A management server's connection, as a list of what was sent: a test
/// reads the calls and answers them by hand.
class fake_transport final : public minecraft::rpc_transport {
public:
    /// What `send` says: whether the connection is open.
    bool open = true;
    std::vector<nlohmann::json> sent;
    /// Where answers go: the client's, or the server's, `receive`.
    std::function<void(std::string_view)> deliver;

    auto send(std::string text) -> bool override {
        if (!open) return false;
        sent.push_back(nlohmann::json::parse(text));
        return true;
    }

    /// The calls of `method` sent and not yet answered.
    [[nodiscard]] auto waiting(std::string_view method) const -> std::vector<nlohmann::json> {
        std::vector<nlohmann::json> found;
        for (const nlohmann::json& each : sent) {
            if (each.value("method", std::string()) == method && !answered_.contains(each.value("id", std::int64_t{0}))) {
                found.push_back(each);
            }
        }
        return found;
    }

    /// Answers the oldest unanswered call of `method` with `result`. False
    /// when there is none.
    auto answer(std::string_view method, const nlohmann::json& result) -> bool {
        for (const nlohmann::json& each : sent) {
            const auto id = each.value("id", std::int64_t{0});
            if (each.value("method", std::string()) != method || answered_.contains(id)) continue;
            answered_.insert(id);
            deliver(nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}.dump());
            return true;
        }
        return false;
    }

    /// Answers it with an error instead.
    auto fail(std::string_view method, int code, std::string_view message) -> bool {
        for (const nlohmann::json& each : sent) {
            const auto id = each.value("id", std::int64_t{0});
            if (each.value("method", std::string()) != method || answered_.contains(id)) continue;
            answered_.insert(id);
            deliver(nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}}.dump());
            return true;
        }
        return false;
    }

    /// A notification from the server, with its one param as the protocol
    /// sends it: in an array.
    auto notify(std::string_view method, const nlohmann::json& param) -> void {
        deliver(nlohmann::json{{"jsonrpc", "2.0"}, {"method", method}, {"params", nlohmann::json::array({param})}}.dump());
    }

    auto notify(std::string_view method) -> void { deliver(nlohmann::json{{"jsonrpc", "2.0"}, {"method", method}}.dump()); }

private:
    std::set<std::int64_t> answered_;
};

} // namespace latibot::testing
