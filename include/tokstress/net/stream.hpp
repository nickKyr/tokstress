#pragma once

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <string>
#include <utility>

namespace tokstress::net {

/// `(error, bytes_transferred)`, as produced by `asio::as_tuple(asio::use_awaitable)`. Every
/// I/O method on `IStream` returns this instead of throwing, so the HTTP layer above can
/// classify failures (`ErrorKind`) without exceptions on the hot path.
using IoResult = std::pair<asio::error_code, std::size_t>;

/// Type-erases "a byte stream that might be TLS" behind one interface, so `Http1Client` writes
/// its read/write loop once regardless of scheme. A future `Http2Client` (docs/design.md 7,
/// decision 3) would implement the same seam one level up, over whichever `IStream` it opens.
class IStream {
public:
    virtual ~IStream() = default;

    /// No-op for plain TCP. For TLS, sets SNI to `sni_host` and performs the handshake.
    virtual asio::awaitable<asio::error_code> async_handshake(const std::string& sni_host) = 0;
    virtual asio::awaitable<IoResult> async_read_some(asio::mutable_buffer buf) = 0;
    virtual asio::awaitable<IoResult> async_write_some(asio::const_buffer buf) = 0;
    virtual void close() = 0;
};

class TcpStream final : public IStream {
public:
    explicit TcpStream(asio::ip::tcp::socket socket) : socket_(std::move(socket)) {}

    asio::awaitable<asio::error_code> async_handshake(const std::string& /*sni_host*/) override {
        co_return asio::error_code{};
    }

    asio::awaitable<IoResult> async_read_some(asio::mutable_buffer buf) override {
        const auto [ec, n] =
            co_await socket_.async_read_some(buf, asio::as_tuple(asio::use_awaitable));
        co_return IoResult{ec, n};
    }

    asio::awaitable<IoResult> async_write_some(asio::const_buffer buf) override {
        const auto [ec, n] =
            co_await socket_.async_write_some(buf, asio::as_tuple(asio::use_awaitable));
        co_return IoResult{ec, n};
    }

    void close() override {
        asio::error_code ec;
        socket_.close(ec);
    }

private:
    asio::ip::tcp::socket socket_;
};

class TlsStream final : public IStream {
public:
    TlsStream(asio::ip::tcp::socket socket, asio::ssl::context& ctx)
        : stream_(std::move(socket), ctx) {}

    asio::awaitable<asio::error_code> async_handshake(const std::string& sni_host) override {
        // SNI must be set before the handshake so virtual-hosted servers present the right cert.
        // Spelled out because the SSL_set_tlsext_host_name() macro contains an old-style cast.
        ::SSL_ctrl(stream_.native_handle(), SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
                   const_cast<char*>(sni_host.c_str()));
        const auto [ec] = co_await stream_.async_handshake(asio::ssl::stream_base::client,
                                                           asio::as_tuple(asio::use_awaitable));
        co_return ec;
    }

    asio::awaitable<IoResult> async_read_some(asio::mutable_buffer buf) override {
        const auto [ec, n] =
            co_await stream_.async_read_some(buf, asio::as_tuple(asio::use_awaitable));
        co_return IoResult{ec, n};
    }

    asio::awaitable<IoResult> async_write_some(asio::const_buffer buf) override {
        const auto [ec, n] =
            co_await stream_.async_write_some(buf, asio::as_tuple(asio::use_awaitable));
        co_return IoResult{ec, n};
    }

    void close() override {
        asio::error_code ec;
        stream_.lowest_layer().close(ec);
    }

private:
    asio::ssl::stream<asio::ip::tcp::socket> stream_;
};

}  // namespace tokstress::net
