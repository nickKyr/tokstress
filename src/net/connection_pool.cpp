#include "tokstress/net/connection_pool.hpp"

#include <algorithm>

namespace tokstress::net {

asio::awaitable<ConnectionPool::Lease> ConnectionPool::acquire(TimePoint deadline) {
    if (!idle_.empty()) {  // never the case while anyone waits: release() serves waiters first
        auto client = std::move(idle_.back());
        idle_.pop_back();
        co_return Lease{std::move(client), Duration::zero()};
    }
    if (max_connections_ == 0 || active_ < max_connections_) {
        ++active_;
        co_return Lease{std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_),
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
            waiter->client = std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_);
        }
        waiter->timer.cancel();
    } else if (reusable) {
        idle_.push_back(std::move(client));
    }
}

asio::awaitable<std::optional<ErrorKind>> ConnectionPool::prewarm(std::size_t count,
                                                                  Duration connect_timeout) {
    std::optional<ErrorKind> last_error;
    Duration wasted = Duration::zero();
    if (max_connections_ != 0) {
        count = std::min(count, max_connections_);
    }
    for (std::size_t i = 0; i < count; ++i) {
        auto client = std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_);
        ++active_;
        const TimePoint started = tokstress::now();
        const auto err = co_await client->ensure_connected(connect_timeout);
        if (err) {
            client->close();
            --active_;
            last_error = err;
            wasted += tokstress::now() - started;
            if (wasted >= connect_timeout) {
                break;
            }
            continue;  // best-effort: a failed prewarm just means one less idle connection
        }
        idle_.push_back(std::move(client));
    }
    co_return last_error;
}

}  // namespace tokstress::net
