#pragma once

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <memory>
#include <string>

#include "tokstress/net/address_book.hpp"
#include "tokstress/net/http_client.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/net/stream.hpp"

namespace tokstress::net {

/// What a failed TCP connect is reported as.
[[nodiscard]] ErrorKind classify_connect_error(const asio::error_code& ec) noexcept;

/// The only `HttpClient` implementation today: one
/// HTTP/1.1 connection, at most one in-flight request (HTTP/1.1 cannot multiplex streams), reused
/// across calls to `send()` while the server allows keep-alive. Owns a 64 KiB read buffer so
/// steady-state reads do not allocate.
class Http1Client final : public HttpClient {
public:
    /// `addresses` is where to connect; without one, the endpoint's host must be an IP literal.
    Http1Client(asio::any_io_executor executor, Endpoint endpoint, asio::ssl::context* ssl_ctx,
                std::shared_ptr<AddressBook> addresses = nullptr);

    asio::awaitable<std::optional<ErrorKind>> ensure_connected(Duration connect_timeout) override;
    asio::awaitable<HttpOutcome> send(const HttpRequest& request, const BodySink& on_body,
                                      const SendDeadlines& deadlines,
                                      std::string* raw_capture) override;
    [[nodiscard]] bool is_open() const override { return stream_ != nullptr; }
    void close() override;

private:
    asio::awaitable<std::optional<ErrorKind>> connect(Duration timeout);

    asio::any_io_executor executor_;
    Endpoint endpoint_;
    asio::ssl::context* ssl_ctx_;
    std::shared_ptr<AddressBook> addresses_;
    std::unique_ptr<IStream> stream_;
    // A non-negative constant, 64 KiB.
    // NOLINTNEXTLINE(bugprone-signed-bitwise)
    std::array<char, 1 << 16> read_array_{};
};

}  // namespace tokstress::net
