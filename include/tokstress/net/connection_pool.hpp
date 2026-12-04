#pragma once

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <atomic>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

#include "tokstress/net/address_book.hpp"
#include "tokstress/net/connect_limiter.hpp"
#include "tokstress/net/http1_client.hpp"
#include "tokstress/net/http_client.hpp"
#include "tokstress/time.hpp"

namespace tokstress::net {

/// Owned by exactly one worker (one `io_context`, single-threaded, so no locking is needed - see
/// docs/design.md 2.5). Keeps `HttpClient`s alive across requests; `max_connections == 0` means
/// unlimited (a new connection opens whenever none is idle); otherwise requests beyond the cap
/// queue in FIFO order.
class ConnectionPool {
public:
    ConnectionPool(asio::any_io_executor executor, Endpoint endpoint, asio::ssl::context* ssl_ctx,
                   std::size_t max_connections, std::size_t connect_limit = 8,
                   std::shared_ptr<AddressBook> addresses = nullptr,
                   Duration max_idle = Duration::zero())
        : executor_(std::move(executor)),
          endpoint_(std::move(endpoint)),
          ssl_ctx_(ssl_ctx),
          max_connections_(max_connections),
          limiter_(executor_, connect_limit),
          addresses_(addresses ? std::move(addresses) : std::make_shared<AddressBook>(endpoint_)),
          max_idle_(max_idle) {}

    struct Lease {
        std::shared_ptr<HttpClient> client;  ///< null if `deadline` passed while waiting
        Duration waited{};                   ///< time spent queueing; zero if there was no queue
    };

    /// Closes connections idle for longer than `max_idle`, then
    /// returns an idle connection, or a new one, or - at `max_connections` - the next one released,
    /// in FIFO order. The client may not be connected yet; the caller calls `ensure_connected()`
    /// and must hand it back with `release()`.
    [[nodiscard]] asio::awaitable<Lease> acquire(TimePoint deadline);

    /// Takes a client back: to the oldest waiter or the idle list if the server allowed keep-alive;
    /// otherwise it is closed and its slot freed (a waiter then gets a new client).
    void release(std::shared_ptr<HttpClient> client, bool keep_alive);

    /// Counts the idle time of all idle (pre-warmed) connections from now on.
    void restart_idle_clock();

    /// Waits for a client's turn to connect. If granted, `connect()` must follow.
    [[nodiscard]] asio::awaitable<ConnectLimiter::Turn> wait_to_connect(TimePoint deadline) {
        return limiter_.acquire(deadline);
    }

    /// Connects after `wait_to_connect()` and lets the next client have its turn.
    [[nodiscard]] asio::awaitable<std::optional<ErrorKind>> connect(
        std::shared_ptr<HttpClient> client, TimePoint deadline);

    /// Opens and connects up to `count` connections up front and returns the last failure if it
    /// fell short (`open_connections()` says how many succeeded). Connects one at a time
    /// and retries failures with a backoff. Gives up once failures and backoff have used up
    /// one `connect_timeout` (10 s if that is unlimited), or after `kMaxFirstAttempts` if no worker
    /// has connected at all
    /// (`opened`, shared by all workers, counts successes). Runs before the run's timeline starts,
    /// so handshake latency never lands inside a measured TTFT.
    asio::awaitable<std::optional<ErrorKind>> prewarm(std::size_t count, Duration connect_timeout,
                                                      std::atomic<std::size_t>& opened);

    static constexpr int kMaxFirstAttempts = 3;

    [[nodiscard]] std::size_t max_connections() const noexcept { return max_connections_; }
    [[nodiscard]] std::size_t open_connections() const noexcept { return active_; }

    [[nodiscard]] std::size_t waiting() const noexcept { return waiters_.size(); }

private:
    struct Waiter {
        asio::steady_timer timer;
        std::shared_ptr<HttpClient> client;  ///< set by `release()` before it cancels `timer`
    };

    struct Idle {
        std::shared_ptr<HttpClient> client;
        TimePoint since;
    };

    void close_idle_too_long();

    asio::any_io_executor executor_;
    Endpoint endpoint_;
    asio::ssl::context* ssl_ctx_;
    std::size_t max_connections_;
    ConnectLimiter limiter_;
    std::shared_ptr<AddressBook> addresses_;
    std::size_t active_ = 0;
    Duration max_idle_;      ///< zero == no limit
    std::deque<Idle> idle_;  ///< longest idle first
    std::deque<std::shared_ptr<Waiter>> waiters_;
};

}  // namespace tokstress::net
