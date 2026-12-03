#pragma once

#include <asio.hpp>
#include <cstddef>
#include <deque>
#include <memory>

#include "tokstress/time.hpp"

namespace tokstress::net {

/// Limits how many connects of one worker run at once, pre-warm and reconnects alike, so that
/// opening many connections does not overrun the server's listen backlog (docs/design.md 2.5).
/// FIFO, single-threaded like the pool that owns it.
class ConnectLimiter {
public:
    /// One worker's share of `total` (--connect-concurrency), but at least 1.
    [[nodiscard]] static constexpr std::size_t share(std::size_t total, std::size_t worker,
                                                     std::size_t workers) {
        const std::size_t n = total / workers + (worker < total % workers ? 1 : 0);
        return n == 0 ? 1 : n;
    }

    ConnectLimiter(asio::any_io_executor executor, std::size_t limit)
        : executor_(std::move(executor)), limit_(limit) {}

    struct Turn {
        bool granted = false;  ///< false if `deadline` passed first
        Duration waited{};     ///< zero if there was no queue
    };

    /// Waits for a slot. Every grant needs one `release()`.
    [[nodiscard]] asio::awaitable<Turn> acquire(TimePoint deadline);

    /// Passes the slot on to the oldest waiter, if any.
    void release();

    [[nodiscard]] std::size_t in_use() const noexcept { return in_use_; }
    [[nodiscard]] std::size_t waiting() const noexcept { return waiters_.size(); }

private:
    struct Waiter {
        asio::steady_timer timer;
        bool granted = false;  ///< set by `release()` before it cancels `timer`
    };

    asio::any_io_executor executor_;
    std::size_t limit_;
    std::size_t in_use_ = 0;
    std::deque<std::shared_ptr<Waiter>> waiters_;
};

}  // namespace tokstress::net
