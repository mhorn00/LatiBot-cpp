#pragma once

#include <dpp/coro/task.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace latibot::minecraft {

/// Why a call has no result (src/modules/minecraft/docs/Minecraft.md §5.1).
struct rpc_error {
    enum class kind : std::uint8_t {
        /// No connection to send it on, or it closed before the answer.
        not_connected,
        /// No answer by its deadline.
        timed_out,
        /// The server answered with an error: `code` and `message` are its.
        server,
        /// The answer was not JSON-RPC.
        bad_reply,
    };

    kind what = kind::server;
    int code = 0;
    std::string message;
};

/// What a call gave: its `result`, or why not.
using rpc_result = std::expected<nlohmann::json, rpc_error>;

/// Where a call's frame goes: the WebSocket, or a test's list.
class rpc_transport {
public:
    virtual ~rpc_transport() = default;

    rpc_transport() = default;
    rpc_transport(const rpc_transport&) = delete;
    auto operator=(const rpc_transport&) -> rpc_transport& = delete;

    /// Sends one text frame. False when there is no open connection.
    virtual auto send(std::string text) -> bool = 0;
};

/// JSON-RPC 2.0 over a transport: numbers each call, matches each answer to
/// its call, and hands notifications on.
///
/// Thread-safe. Answers arrive on the transport's thread, and each call's
/// handler runs there, with no lock held, so a handler may call again.
class rpc_client {
public:
    using reply_handler = std::function<void(rpc_result)>;
    /// A notification's method, and its params as they came.
    using notification_handler = std::function<void(std::string_view method, const nlohmann::json& params)>;

    rpc_client(rpc_transport& transport, notification_handler on_notification);

    /// Calls `method`. `done` runs exactly once: with the answer, or with the
    /// reason there is none, which may be at once, before this returns.
    /// `params` is sent as it is, positional (an array), the way the
    /// management server takes it; null sends none.
    auto call(std::string_view method, nlohmann::json params, std::chrono::steady_clock::time_point deadline, reply_handler done) -> void;

    /// The same, to await.
    [[nodiscard]] auto call(std::string_view method, nlohmann::json params, std::chrono::steady_clock::time_point deadline)
        -> dpp::task<rpc_result>;

    /// One frame from the server.
    auto receive(std::string_view text) -> void;

    /// Ends every call waiting for an answer, with `why`: the connection
    /// closed, or the client is going away.
    auto fail_all(const rpc_error& why) -> void;

    /// Ends the calls whose deadline has passed.
    auto expire(std::chrono::steady_clock::time_point now) -> void;

    /// How many calls are waiting for an answer.
    [[nodiscard]] auto waiting() const -> std::size_t;

private:
    struct pending {
        std::chrono::steady_clock::time_point deadline;
        reply_handler done;
    };

    rpc_transport* transport_;
    notification_handler on_notification_;

    mutable std::mutex mutex_;
    std::int64_t next_id_ = 1;
    std::map<std::int64_t, pending> pending_;
};

/// A call's error as one line, for a reply or the log.
[[nodiscard]] auto describe(const rpc_error& error) -> std::string;

} // namespace latibot::minecraft
