// JSON-RPC over the management server's connection: calls, answers,
// errors, notifications, timeouts (src/modules/minecraft/docs/Minecraft.md §5.1).

#include "rpc.hpp"

#include "fake_transport.hpp"

#include "support/finished_within.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

using latibot::minecraft::rpc_client;
using latibot::minecraft::rpc_error;
using latibot::minecraft::rpc_result;
using latibot::testing::fake_transport;

namespace {

constexpr auto later = std::chrono::steady_clock::time_point{} + std::chrono::seconds{10};

struct notified {
    std::string method;
    nlohmann::json params;
};

struct harness {
    fake_transport transport;
    std::vector<notified> notifications;
    rpc_client client{transport, [this](std::string_view method, const nlohmann::json& params) {
                          notifications.push_back({std::string(method), params});
                      }};

    harness() {
        transport.deliver = [this](std::string_view text) { client.receive(text); };
    }
};

} // namespace

TEST_CASE("a call is a numbered JSON-RPC 2.0 frame, and its answer goes to its handler", "[minecraft]") {
    harness test;
    std::optional<rpc_result> got;
    test.client.call("minecraft:players", nullptr, later, [&](rpc_result result) { got = std::move(result); });

    REQUIRE(test.transport.sent.size() == 1);
    const nlohmann::json& frame = test.transport.sent.front();
    CHECK(frame["jsonrpc"] == "2.0");
    CHECK(frame["method"] == "minecraft:players");
    CHECK(frame["id"].is_number_integer());
    // No params at all when there are none, as the server expects.
    CHECK_FALSE(frame.contains("params"));
    CHECK(test.client.waiting() == 1);

    REQUIRE(test.transport.answer("minecraft:players", nlohmann::json::array({{{"id", "a"}, {"name", "Steve"}}})));
    REQUIRE(got.has_value());
    REQUIRE(got->has_value());
    CHECK((**got)[0]["name"] == "Steve");
    CHECK(test.client.waiting() == 0);
}

TEST_CASE("params go as they are given, positional", "[minecraft]") {
    harness test;
    test.client.call("minecraft:server/save", nlohmann::json::array({true}), later, [](const rpc_result&) {});
    CHECK(test.transport.sent.front()["params"] == nlohmann::json::array({true}));
}

TEST_CASE("each call gets its own answer, whatever order they come in", "[minecraft]") {
    harness test;
    std::optional<rpc_result> first;
    std::optional<rpc_result> second;
    test.client.call("one", nullptr, later, [&](rpc_result result) { first = std::move(result); });
    test.client.call("two", nullptr, later, [&](rpc_result result) { second = std::move(result); });

    REQUIRE(test.transport.answer("two", 2));
    CHECK_FALSE(first.has_value());
    REQUIRE(test.transport.answer("one", 1));
    CHECK(**first == 1);
    CHECK(**second == 2);
}

TEST_CASE("an error answer is the server's code and message", "[minecraft]") {
    harness test;
    std::optional<rpc_result> got;
    test.client.call("nope", nullptr, later, [&](rpc_result result) { got = std::move(result); });
    REQUIRE(test.transport.fail("nope", -32601, "Method not found"));

    REQUIRE(got.has_value());
    REQUIRE_FALSE(got->has_value());
    CHECK(got->error().what == rpc_error::kind::server);
    CHECK(got->error().code == -32601);
    CHECK(got->error().message == "Method not found");
    CHECK(latibot::minecraft::describe(got->error()).contains("Method not found"));
}

TEST_CASE("a call with no connection fails at once", "[minecraft]") {
    harness test;
    test.transport.open = false;
    std::optional<rpc_result> got;
    test.client.call("minecraft:players", nullptr, later, [&](rpc_result result) { got = std::move(result); });
    REQUIRE(got.has_value());
    CHECK(got->error().what == rpc_error::kind::not_connected);
    CHECK(test.client.waiting() == 0);
}

TEST_CASE("a call unanswered by its deadline times out, and a late answer is ignored", "[minecraft]") {
    harness test;
    std::optional<rpc_result> got;
    test.client.call("slow", nullptr, later, [&](rpc_result result) { got = std::move(result); });

    test.client.expire(later - std::chrono::seconds{1});
    CHECK_FALSE(got.has_value());
    test.client.expire(later);
    REQUIRE(got.has_value());
    CHECK(got->error().what == rpc_error::kind::timed_out);

    got.reset();
    test.transport.answer("slow", 1);
    CHECK_FALSE(got.has_value());
}

TEST_CASE("closing the connection fails every waiting call", "[minecraft]") {
    harness test;
    int failed = 0;
    for (int each = 0; each < 3; ++each) {
        test.client.call("x", nullptr, later, [&](const rpc_result& result) {
            if (!result.has_value() && result.error().what == rpc_error::kind::not_connected) ++failed;
        });
    }
    test.client.fail_all({.what = rpc_error::kind::not_connected, .code = 0, .message = "closed"});
    CHECK(failed == 3);
    CHECK(test.client.waiting() == 0);
}

TEST_CASE("a notification goes to the notification handler, params and all", "[minecraft]") {
    harness test;
    test.transport.notify("minecraft:notification/players/joined", {{"id", "a"}, {"name", "Steve"}});
    REQUIRE(test.notifications.size() == 1);
    CHECK(test.notifications.front().method == "minecraft:notification/players/joined");
    CHECK(test.notifications.front().params[0]["name"] == "Steve");
}

TEST_CASE("what isn't JSON-RPC is ignored", "[minecraft]") {
    harness test;
    test.client.receive("not json");
    test.client.receive("[1, 2]");
    test.client.receive(R"({"jsonrpc":"2.0","id":99,"result":1})");
    CHECK(test.notifications.empty());
}

TEST_CASE("a call can be awaited", "[minecraft]") {
    harness test;
    auto awaited = test.client.call("minecraft:server/status", nullptr, later);
    REQUIRE(test.transport.answer("minecraft:server/status", {{"started", true}}));
    const auto got = latibot::testing::finished_within(std::move(awaited), std::chrono::seconds{5});
    REQUIRE(got.has_value());
    REQUIRE(got->has_value());
    CHECK((**got)["started"] == true);
}
