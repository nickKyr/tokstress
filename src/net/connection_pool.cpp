#include "tokstress/net/connection_pool.hpp"

namespace tokstress::net {

asio::awaitable<std::shared_ptr<HttpClient>> ConnectionPool::acquire() {
    while (true) {
        if (!idle_.empty()) {
            auto client = idle_.back();
            idle_.pop_back();
            co_return client;
        }
        if (max_connections_ == 0 || active_ < max_connections_) {
            ++active_;
            co_return std::make_shared<Http1Client>(executor_, endpoint_, ssl_ctx_);
        }
        // At the connection cap: wait briefly for one to free up rather than failing the
        // request. This is a FIFO-ish backpressure point, not a hard limit violation - the
        // resulting wait shows up in schedule_delay/TTFT, which is the honest outcome
        // (docs/design.md 3.2).
        asio::steady_timer timer(executor_);
        timer.expires_after(std::chrono::milliseconds(1));
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
    }
}

void ConnectionPool::release(std::shared_ptr<HttpClient> client, bool keep_alive) {
    if (keep_alive && client->is_open()) {
        idle_.push_back(std::move(client));
    } else {
        client->close();
        --active_;
    }
}

asio::awaitable<std::optional<ErrorKind>> ConnectionPool::prewarm(std::size_t count,
                                                                  Duration connect_timeout) {
    std::optional<ErrorKind> last_error;
    Duration wasted = Duration::zero();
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
