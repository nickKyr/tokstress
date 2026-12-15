#pragma once

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace tokstress::net {

/// `(error, bytes_transferred)`, as produced by `asio::as_tuple(asio::use_awaitable)`. Every
/// I/O method on `IStream` returns this instead of throwing, so the HTTP layer above can
/// classify failures (`ErrorKind`) without exceptions on the hot path.
using IoResult = std::pair<asio::error_code, std::size_t>;

/// Type-erases "a byte stream that might be TLS" behind one interface, so `Http1Client` writes
/// its read/write loop once regardless of scheme. A future `Http2Client` would
/// implement the same seam one level up, over whichever `IStream` it opens.
class IStream {
public:
    IStream() = default;
    virtual ~IStream() = default;

    /// No-op for plain TCP. For TLS, sets SNI to `sni_host` and performs the handshake.
    virtual asio::awaitable<asio::error_code> async_handshake(const std::string& sni_host) = 0;
    virtual asio::awaitable<IoResult> async_read_some(asio::mutable_buffer buf) = 0;
    virtual asio::awaitable<IoResult> async_write_some(asio::const_buffer buf) = 0;
    virtual void close() = 0;

protected:
    // Not through the interface (that would slice), only by a derived class (C.67).
    IStream(const IStream&) = default;
    IStream& operator=(const IStream&) = default;
    IStream(IStream&&) = default;
    IStream& operator=(IStream&&) = default;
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
        // The connection is discarded either way: a failed close leaves nothing to do.
        // NOLINTNEXTLINE(bugprone-unused-return-value)
        socket_.close(ec);
    }

private:
    asio::ip::tcp::socket socket_;
};

/// Whether a TLS connection to `host` names it in SNI: a DNS name does, an IP address (v4, or v6
/// with or without brackets) does not (RFC 6066 3).
[[nodiscard]] inline bool sends_sni(std::string_view host) {
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    asio::error_code ec;
    (void)asio::ip::make_address(host, ec);
    return static_cast<bool>(ec);
}

class TlsStream final : public IStream {
public:
    TlsStream(asio::ip::tcp::socket socket, asio::ssl::context& ctx)
        : stream_(std::move(socket), ctx) {}

    /// Fails unless the server's certificate chains to a trusted CA (the context's `verify_peer`)
    /// and is for `sni_host`: one of its DNS names, or its IP address for an IP literal.
    asio::awaitable<asio::error_code> async_handshake(const std::string& sni_host) override {
        // SNI must be set before the handshake so virtual-hosted servers present the right cert,
        // and only for a DNS name: RFC 6066 3 does not allow an IP address in it.
        if (sends_sni(sni_host)) {
            // Spelled out because the SSL_set_tlsext_host_name() macro has an old-style cast;
            // OpenSSL's C API takes the name as void* but does not modify it.
            ::SSL_ctrl(stream_.native_handle(), SSL_CTRL_SET_TLSEXT_HOSTNAME,
                       TLSEXT_NAMETYPE_host_name,
                       const_cast<char*>(sni_host.c_str()));  // NOLINT(*-const-cast)
        }
        // A valid chain alone is not enough: any CA-signed certificate, for any site, has one.
        asio::error_code verify_ec;
        // The same error is in verify_ec, checked just below.
        // NOLINTNEXTLINE(bugprone-unused-return-value)
        stream_.set_verify_callback(asio::ssl::host_name_verification(sni_host), verify_ec);
        if (verify_ec) {
            co_return verify_ec;
        }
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
        // The connection is discarded either way: a failed close leaves nothing to do.
        // NOLINTNEXTLINE(bugprone-unused-return-value)
        stream_.lowest_layer().close(ec);
    }

private:
    asio::ssl::stream<asio::ip::tcp::socket> stream_;
};

}  // namespace tokstress::net
