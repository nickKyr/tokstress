#pragma once

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <memory>
#include <vector>

#include "tokstress/net/http1_client.hpp"
#include "tokstress/net/http_client.hpp"
#include "tokstress/time.hpp"

namespace tokstress::net {

/// Owned by exactly one worker (one `io_context`, single-threaded, so no locking is needed - see
/// docs/design.md 2.5). Keeps `HttpClient`s alive across requests; `max_connections == 0` means
/// unlimited (a new connection opens whenever none is idle).
class ConnectionPool {
public:
    ConnectionPool(asio::any_io_executor executor, Endpoint endpoint, asio::ssl::context* ssl_ctx,
                   std::size_t max_connections)
        : executor_(std::move(executor)),
          endpoint_(std::move(endpoint)),
          ssl_ctx_(ssl_ctx),
          max_connections_(max_connections) {}

    /// Returns an idle connection, or opens a new one (waiting briefly if at `max_connections`).
    /// The returned client may not be connected yet; the caller calls `ensure_connected()`.
    [[nodiscard]] asio::awaitable<std::shared_ptr<HttpClient>> acquire();

    /// Returns a client to the pool if the server allowed keep-alive, otherwise closes it and
    /// frees its slot.
    void release(std::shared_ptr<HttpClient> client, bool keep_alive);

    /// Opens and connects up to `count` connections up front and returns the last failure, if any
    /// (`open_connections()` says how many succeeded). Failed attempts are skipped, but pre-warming
    /// stops once they have used up one `connect_timeout` in total. Sequential; this runs before
    /// the run's timeline starts, so handshake latency never lands inside a measured TTFT -
    /// docs/design.md decision "`--prewarm-connections` on by default").
    asio::awaitable<std::optional<ErrorKind>> prewarm(std::size_t count, Duration connect_timeout);

    [[nodiscard]] std::size_t open_connections() const noexcept { return active_; }

private:
    asio::any_io_executor executor_;
    Endpoint endpoint_;
    asio::ssl::context* ssl_ctx_;
    std::size_t max_connections_;
    std::size_t active_ = 0;
    std::vector<std::shared_ptr<HttpClient>> idle_;
};

}  // namespace tokstress::net
