#pragma once

#include <dpp/coro/async.h>
#include <dpp/coro/task.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

namespace latibot::util {

/// One thread that runs blocking work in turn, off Discord's threads: an
/// RCON command, or a configured control command such as minecraft's and
/// imagegen's.
class blocking_worker {
public:
    blocking_worker() : thread_([this](const std::stop_token& stopping) { work(stopping); }) {}

    /// Stops the thread, once the job it is running ends.
    ~blocking_worker() = default;

    blocking_worker(const blocking_worker&) = delete;
    auto operator=(const blocking_worker&) -> blocking_worker& = delete;
    blocking_worker(blocking_worker&&) = delete;
    auto operator=(blocking_worker&&) -> blocking_worker& = delete;

    /// Runs `job` on the worker, after anything queued before it, and gives
    /// what it returned. Work still queued when the worker is destroyed never
    /// runs, and whoever awaits it waits for good, which only happens as the
    /// bot stops.
    template <typename T>
    [[nodiscard]] auto run(std::function<T()> job) -> dpp::task<T> {
        co_return co_await dpp::async<T>{[&](auto&& complete) { post([job = std::move(job), complete]() mutable { complete(job()); }); }};
    }

private:
    auto post(std::function<void()> job) -> void {
        {
            const std::scoped_lock lock(mutex_);
            queue_.push_back(std::move(job));
        }
        ready_.notify_one();
    }

    auto work(const std::stop_token& stopping) -> void {
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock lock(mutex_);
                // Woken by a stop request too: the wait is given the token.
                if (!ready_.wait(lock, stopping, [&] { return !queue_.empty(); })) return;
                job = std::move(queue_.front());
                queue_.pop_front();
            }
            job();
        }
    }

    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::deque<std::function<void()>> queue_;
    /// Last, so it stops before the queue it reads goes.
    std::jthread thread_;
};

} // namespace latibot::util
