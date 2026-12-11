#include "rpc.hpp"

#include "core/util/log.hpp"

#include <dpp/coro/async.h>

#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace latibot::minecraft {

rpc_client::rpc_client(rpc_transport& transport, notification_handler on_notification)
    : transport_(&transport), on_notification_(std::move(on_notification)) {}

auto rpc_client::call(std::string_view method, nlohmann::json params, std::chrono::steady_clock::time_point deadline, reply_handler done)
    -> void {
    std::int64_t id = 0;
    {
        const std::scoped_lock lock(mutex_);
        id = next_id_++;
        pending_.emplace(id, pending{.deadline = deadline, .done = std::move(done)});
    }

    nlohmann::json frame = {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
    if (!params.is_null()) frame["params"] = std::move(params);

    if (transport_->send(frame.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))) return;

    // Not sent: unless the connection closing ended it already, it ends here.
    reply_handler failed;
    {
        const std::scoped_lock lock(mutex_);
        const auto found = pending_.find(id);
        if (found == pending_.end()) return;
        failed = std::move(found->second.done);
        pending_.erase(found);
    }
    failed(std::unexpected(rpc_error{.what = rpc_error::kind::not_connected, .code = 0, .message = "not connected"}));
}

auto rpc_client::call(std::string_view method, nlohmann::json params, std::chrono::steady_clock::time_point deadline)
    -> dpp::task<rpc_result> {
    // Copied into the frame: `method` may not outlive the first suspension.
    const std::string name(method);
    co_return co_await dpp::async<rpc_result>{[&](auto&& complete) {
        call(name, std::move(params), deadline, [complete](rpc_result result) mutable { complete(std::move(result)); });
    }};
}

auto rpc_client::receive(std::string_view text) -> void {
    nlohmann::json frame = nlohmann::json::parse(text, nullptr, false);
    if (frame.is_discarded() || !frame.is_object()) {
        util::log().warn("the Minecraft management server sent something that is not JSON: {}", text.substr(0, 200));
        return;
    }

    const auto method = frame.find("method");
    const auto id = frame.find("id");
    if (method != frame.end() && method->is_string() && (id == frame.end() || id->is_null())) {
        static const nlohmann::json none;
        const auto params = frame.find("params");
        on_notification_(method->get_ref<const std::string&>(), params == frame.end() ? none : *params);
        return;
    }

    if (id == frame.end() || !id->is_number_integer()) {
        util::log().warn("the Minecraft management server answered nothing we asked: {}", text.substr(0, 200));
        return;
    }

    reply_handler done;
    {
        const std::scoped_lock lock(mutex_);
        const auto found = pending_.find(id->get<std::int64_t>());
        // Already timed out, most likely.
        if (found == pending_.end()) return;
        done = std::move(found->second.done);
        pending_.erase(found);
    }

    if (const auto error = frame.find("error"); error != frame.end()) {
        rpc_error failed{.what = rpc_error::kind::server, .code = 0, .message = "error"};
        if (error->is_object()) {
            failed.code = error->value("code", 0);
            failed.message = error->value("message", std::string("error"));
            if (const auto data = error->find("data"); data != error->end()) {
                failed.message += ": " + (data->is_string() ? data->get<std::string>() : data->dump());
            }
        }
        done(std::unexpected(std::move(failed)));
        return;
    }

    const auto result = frame.find("result");
    if (result == frame.end()) {
        done(std::unexpected(rpc_error{.what = rpc_error::kind::bad_reply, .code = 0, .message = "an answer with no result"}));
        return;
    }
    done(std::move(*result));
}

auto rpc_client::fail_all(const rpc_error& why) -> void {
    std::map<std::int64_t, pending> failed;
    {
        const std::scoped_lock lock(mutex_);
        failed.swap(pending_);
    }
    for (auto& [id, each] : failed) {
        each.done(std::unexpected(why));
    }
}

auto rpc_client::expire(std::chrono::steady_clock::time_point now) -> void {
    std::vector<reply_handler> expired;
    {
        const std::scoped_lock lock(mutex_);
        for (auto each = pending_.begin(); each != pending_.end();) {
            if (each->second.deadline <= now) {
                expired.push_back(std::move(each->second.done));
                each = pending_.erase(each);
            } else {
                ++each;
            }
        }
    }
    for (reply_handler& done : expired) {
        done(std::unexpected(rpc_error{.what = rpc_error::kind::timed_out, .code = 0, .message = "no answer in time"}));
    }
}

auto rpc_client::waiting() const -> std::size_t {
    const std::scoped_lock lock(mutex_);
    return pending_.size();
}

auto describe(const rpc_error& error) -> std::string {
    switch (error.what) {
    case rpc_error::kind::not_connected:
        return "i'm not connected to the server";
    case rpc_error::kind::timed_out:
        return "the server didn't answer in time";
    case rpc_error::kind::bad_reply:
        return std::format("the server's answer made no sense ({})", error.message);
    case rpc_error::kind::server:
        break;
    }
    return std::format("the server said no: {} ({})", error.message, error.code);
}

} // namespace latibot::minecraft
