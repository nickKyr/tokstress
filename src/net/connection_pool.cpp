#include "tokstress/net/connection_pool.hpp"

#include <algorithm>

namespace tokstress::net {

namespace {
constexpr Duration kMinPrewarmBackoff = std::chrono::milliseconds(5);
constexpr Duration kUnlimitedPrewarmBudget = std::chrono::seconds(10);
constexpr Duration kMaxPrewarmBackoff = std::chrono::milliseconds(100);
}  // namespace

asio::awaitable<ConnectionPool::Lease> ConnectionPool::acquire(TimePoint deadline) {
    close_idle_too_long();
    if (!idle_.empty()) {  // never the case while anyone waits: release() serves waiters first
        auto client = std::move(idle_.back().client);
        idle_.pop_back();
        co_return Lease{std::move(client), Duration::zero()};
    }
    if (max_connections_ == 0 || active_ < max_connections_) {
        ++active_;
        co_return Lease{std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_, addresses_),
                        Duration::zero()};
    }
    // At the cap. Latency runs from the scheduled time, so this wait is part of it; it is also
    // reported on its own (docs/design.md 2.5, 3.2).
    const TimePoint start = tokstress::now();
    auto waiter =
        std::make_shared<Waiter>(Waiter{asio::steady_timer(executor_, deadline), nullptr});
    waiters_.push_back(waiter);
    co_await waiter->timer.async_wait(asio::as_tuple(asio::use_awaitable));
    if (!waiter->client) {  // timed out; if release() got in first, the client is ours regardless
        std::erase(waiters_, waiter);
    }
    co_return Lease{std::move(waiter->client), tokstress::now() - start};
}

void ConnectionPool::release(std::shared_ptr<HttpClient> client, bool keep_alive) {
    const bool reusable = keep_alive && client->is_open();
    if (!reusable) {
        client->close();
        --active_;
    }
    if (!waiters_.empty()) {
        const auto waiter = std::move(waiters_.front());
        waiters_.pop_front();
        if (reusable) {
            waiter->client = std::move(client);
        } else {
            ++active_;
            waiter->client =
                std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_, addresses_);
        }
        waiter->timer.cancel();
    } else if (reusable) {
        idle_.push_back(Idle{std::move(client), tokstress::now()});
    }
}

void ConnectionPool::close_idle_too_long() {
    if (max_idle_ <= Duration::zero() || idle_.empty()) {
        return;
    }
    const TimePoint oldest = tokstress::now() - max_idle_;
    while (!idle_.empty() && idle_.front().since < oldest) {
        idle_.front().client->close();
        idle_.pop_front();
        --active_;
    }
}

void ConnectionPool::restart_idle_clock() {
    const TimePoint now = tokstress::now();
    for (auto& idle : idle_) {
        idle.since = now;
    }
}

asio::awaitable<std::optional<ErrorKind>> ConnectionPool::connect(
    std::shared_ptr<HttpClient> client, TimePoint deadline) {
    std::optional<ErrorKind> err;
    try {
        err = co_await client->ensure_connected(deadline - tokstress::now());
    } catch (...) {
        limiter_.release();  // or every later connect would wait for this slot
        throw;
    }
    limiter_.release();
    co_return err;
}

asio::awaitable<std::optional<ErrorKind>> ConnectionPool::prewarm(
    std::size_t count, Duration connect_timeout, std::atomic<std::size_t>& opened) {
    if (max_connections_ != 0) {
        count = std::min(count, max_connections_);
    }
    Duration wasted = Duration::zero();  ///< on failed connects and backoff, over all connections
    // No limit on a connect must not mean retrying refused ones forever.
    const Duration budget =
        connect_timeout > Duration::zero() ? connect_timeout : kUnlimitedPrewarmBudget;
    asio::steady_timer timer(executor_);
    for (std::size_t i = 0; i < count; ++i) {
        auto client = std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_, addresses_);
        ++active_;
        Duration backoff = kMinPrewarmBackoff;
        for (int attempt = 1;; ++attempt) {
            const TimePoint started = tokstress::now();
            const TimePoint deadline = deadline_after(started, connect_timeout);
            auto err = std::optional(ErrorKind::ConnectTimeout);
            if ((co_await wait_to_connect(deadline)).granted) {
                err = co_await connect(client, deadline);
            }
            if (!err) {
                opened.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            wasted += tokstress::now() - started + backoff;
            const bool nobody_connected =
                opened.load(std::memory_order_relaxed) == 0 && attempt >= kMaxFirstAttempts;
            if (nobody_connected || wasted >= budget) {
                client->close();
                --active_;
                co_return err;
            }
            timer.expires_after(backoff);
            co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
            backoff = std::min(backoff * 2, kMaxPrewarmBackoff);
        }
        idle_.push_back(Idle{std::move(client), tokstress::now()});
    }
    co_return std::nullopt;
}

}  // namespace tokstress::net
