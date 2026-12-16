#include "tokstress/net/http1_client.hpp"

#include <algorithm>
#include <asio/experimental/awaitable_operators.hpp>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <utility>

#include "tokstress/net/retry_after.hpp"
#include "tokstress/time.hpp"

namespace tokstress::net {

namespace {

using namespace asio::experimental::awaitable_operators;

[[nodiscard]] std::string_view trim(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) {
        ++b;
    }
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) {
        --e;
    }
    return s.substr(b, e - b);
}

[[nodiscard]] std::string ascii_lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

[[nodiscard]] bool ci_contains(std::string_view haystack, std::string_view needle) {
    const std::string h = ascii_lower(haystack);
    const std::string n = ascii_lower(needle);
    return h.find(n) != std::string::npos;
}

[[nodiscard]] std::optional<std::size_t> parse_size(std::string_view s) {
    s = trim(s);
    std::size_t value = 0;
    const auto* begin = s.data();
    const auto* end = s.data() + s.size();
    const auto res = std::from_chars(begin, end, value);
    if (res.ec != std::errc{} || res.ptr != end) {
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] std::optional<std::size_t> parse_hex_size(std::string_view s) {
    const auto semi = s.find(';');  // chunk extensions are ignored
    if (semi != std::string_view::npos) {
        s = s.substr(0, semi);
    }
    s = trim(s);
    if (s.empty()) {
        return std::nullopt;
    }
    std::size_t value = 0;
    const auto* const end = s.data() + s.size();
    // From_chars is given the end pointer, so no terminator is needed.
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
    const auto res = std::from_chars(s.data(), end, value, 16);
    // Not hex, or too large for size_t (from_chars reports it instead of wrapping around).
    if (res.ec != std::errc{} || res.ptr != end) {
        return std::nullopt;
    }
    return value;
}

/// A line of the status line, headers or chunk framing: `end` is where its text ends, `next` where
/// the next line starts. Lines end in CRLF or, from lenient servers, a bare LF (RFC 9112 2.2).
struct Line {
    std::size_t end;
    std::size_t next;
};

[[nodiscard]] std::optional<Line> find_line(const std::string& buf, std::size_t pos) {
    const auto nl = buf.find('\n', pos);
    if (nl == std::string::npos) {
        return std::nullopt;
    }
    return Line{nl > pos && buf[nl - 1] == '\r' ? nl - 1 : nl, nl + 1};
}

[[nodiscard]] std::string serialize_request(const HttpRequest& request, const Endpoint& endpoint) {
    std::string wire;
    wire.reserve(256 + request.body.size());
    wire.append(request.method)
        .append(" ")
        .append(endpoint.base_path)
        .append(request.target)
        .append(" HTTP/1.1\r\n");
    wire.append("Host: ").append(endpoint.host).append(":").append(endpoint.port).append("\r\n");
    wire.append("Connection: keep-alive\r\n");
    bool has_content_length = false;
    bool has_accept_encoding = false;
    for (const auto& [name, value] : request.headers) {
        const std::string lower = ascii_lower(name);
        has_content_length = has_content_length || lower == "content-length";
        has_accept_encoding = has_accept_encoding || lower == "accept-encoding";
        wire.append(name).append(": ").append(value).append("\r\n");
    }
    if (!has_content_length) {
        wire.append("Content-Length: ").append(std::to_string(request.body.size())).append("\r\n");
    }
    if (!has_accept_encoding) {
        // The stream is parsed as it arrives; a compressed one would be bytes without events.
        wire.append("Accept-Encoding: identity\r\n");
    }
    wire.append("\r\n").append(request.body);
    return wire;
}

}  // namespace

ErrorKind classify_connect_error(const asio::error_code& ec) noexcept {
    if (ec == asio::error::connection_refused) {
        return ErrorKind::ConnectRefused;
    }
    if (ec == asio::error::connection_reset) {
        return ErrorKind::ConnectReset;
    }
    return ErrorKind::ConnectFailed;
}

Http1Client::Http1Client(asio::any_io_executor executor, Endpoint endpoint,
                         asio::ssl::context* ssl_ctx, std::shared_ptr<AddressBook> addresses)
    : executor_(std::move(executor)),
      endpoint_(std::move(endpoint)),
      ssl_ctx_(ssl_ctx),
      addresses_(addresses ? std::move(addresses) : std::make_shared<AddressBook>(endpoint_)) {}

void Http1Client::close() {
    if (stream_) {
        stream_->close();
        stream_.reset();
    }
}

asio::awaitable<std::optional<ErrorKind>> Http1Client::ensure_connected(Duration connect_timeout) {
    if (stream_) {
        co_return std::nullopt;
    }

    const auto err = co_await connect(connect_timeout);
    if (err) {
        addresses_->on_connect_failed();
    } else {
        addresses_->on_connected();
    }
    co_return err;
}

asio::awaitable<std::optional<ErrorKind>> Http1Client::connect(Duration timeout) {
    const AddressBook::Addresses targets = addresses_->addresses();
    if (targets.empty()) {
        co_return ErrorKind::ConnectFailed;
    }

    asio::ip::tcp::socket socket(executor_);
    asio::steady_timer timer(executor_);
    timer.expires_after(timeout);
    auto connect_result =
        co_await (asio::async_connect(socket, targets, asio::as_tuple(asio::use_awaitable)) ||
                  timer.async_wait(asio::as_tuple(asio::use_awaitable)));
    if (connect_result.index() == 1) {
        co_return ErrorKind::ConnectTimeout;
    }
    const auto& [connect_ec, used_endpoint] = std::get<0>(connect_result);
    (void)used_endpoint;
    if (connect_ec) {
        co_return classify_connect_error(connect_ec);
    }
    // Nagle's algorithm batches small writes, which otherwise adds a few ms of jitter to every
    // token - unacceptable against the sub-millisecond TTFT/TPOT accuracy target.
    {
        asio::error_code nodelay_ec;
        // Cannot fail on a connected TCP socket unless it is broken, and the request then fails.
        // NOLINTNEXTLINE(bugprone-unused-return-value)
        socket.set_option(asio::ip::tcp::no_delay(true), nodelay_ec);
    }

    if (endpoint_.use_tls) {
        stream_ = std::make_unique<TlsStream>(std::move(socket), *ssl_ctx_);
    } else {
        stream_ = std::make_unique<TcpStream>(std::move(socket));
    }
    // Same deadline as the connect: a server that accepts and then stays silent must not hold up
    // the connects waiting behind this one.
    auto handshake = co_await (stream_->async_handshake(endpoint_.host) ||
                               timer.async_wait(asio::as_tuple(asio::use_awaitable)));
    if (handshake.index() == 1) {
        close();
        co_return ErrorKind::ConnectTimeout;
    }
    if (std::get<0>(handshake)) {
        stream_.reset();
        co_return ErrorKind::ConnectFailed;
    }
    co_return std::nullopt;
}

asio::awaitable<HttpOutcome> Http1Client::send(const HttpRequest& request, const BodySink& on_body,
                                               const SendDeadlines& deadlines,
                                               std::string* raw_capture) {
    HttpOutcome outcome;
    if (!stream_) {
        outcome.error = ErrorKind::ConnectFailed;
        co_return outcome;
    }

    // Absolute limits, never re-armed per read: a server that keeps dripping bytes must still hit
    // them. `limit()` is the earliest one that still applies, and the error it stands for - the
    // client giving up is never a disconnect.
    bool first_byte_seen = false;
    bool first_token_seen = false;
    const auto limit = [&]() -> std::pair<TimePoint, ErrorKind> {
        std::pair<TimePoint, ErrorKind> earliest{deadlines.request, ErrorKind::RequestTimeout};
        if (!first_token_seen && deadlines.first_token <= earliest.first) {
            earliest = {deadlines.first_token, ErrorKind::TtftTimeout};
        }
        if (!first_byte_seen && deadlines.first_byte <= earliest.first) {
            earliest = {deadlines.first_byte, ErrorKind::FirstByteTimeout};
        }
        return earliest;
    };
    const auto deliver = [&](std::string_view body) {
        if (on_body(body)) {
            first_token_seen = true;
        }
    };

    const std::string wire = serialize_request(request, endpoint_);
    {
        std::size_t written = 0;
        while (written < wire.size()) {
            const auto [when, kind] = limit();
            if (tokstress::now() >= when) {
                if (outcome.request_sent) {
                    close();  // a partial request is on the wire
                }
                outcome.error = kind;
                co_return outcome;
            }
            outcome.request_sent = true;
            asio::steady_timer timer(executor_);
            timer.expires_at(when);
            const auto result = co_await (stream_->async_write_some(asio::buffer(
                                              wire.data() + written, wire.size() - written)) ||
                                          timer.async_wait(asio::as_tuple(asio::use_awaitable)));
            if (result.index() == 1) {
                close();
                outcome.error = kind;
                co_return outcome;
            }
            const auto& [ec, n] = std::get<0>(result);
            if (ec) {
                close();
                outcome.error = ErrorKind::NoResponse;  // nothing has been read yet
                co_return outcome;
            }
            written += n;
        }
    }

    std::string buf;
    std::size_t pos = 0;

    // Reads more bytes into `buf`. On failure says whether we gave up (a timeout) or the connection
    // ended.
    auto fill_more = [&]() -> asio::awaitable<std::optional<ErrorKind>> {
        const auto [when, kind] = limit();
        if (tokstress::now() >= when) {
            co_return kind;  // always-ready data must not win the race below forever
        }
        asio::steady_timer timer(executor_);
        timer.expires_at(when);
        auto result = co_await (stream_->async_read_some(asio::buffer(read_array_)) ||
                                timer.async_wait(asio::as_tuple(asio::use_awaitable)));
        if (result.index() == 1) {
            co_return kind;
        }
        const auto& [ec, n] = std::get<0>(result);
        if (ec || n == 0) {
            co_return first_byte_seen ? ErrorKind::MidStreamDisconnect : ErrorKind::NoResponse;
        }
        if (!first_byte_seen) {
            outcome.first_byte_at = tokstress::now();
            first_byte_seen = true;
        }
        buf.append(read_array_.data(), n);
        if (raw_capture != nullptr) {
            raw_capture->append(read_array_.data(), n);
        }
        co_return std::nullopt;
    };

    // Waits until the line starting at `pos` is complete; nullopt (connection closed) if it fails.
    auto read_line = [&]() -> asio::awaitable<std::optional<Line>> {
        auto line = find_line(buf, pos);
        while (!line) {
            const auto err = co_await fill_more();
            if (err) {
                close();
                outcome.error = *err;
                co_return std::nullopt;
            }
            line = find_line(buf, pos);
        }
        co_return line;
    };

    // ---- status line ----
    {
        const auto line = co_await read_line();
        if (!line) {
            co_return outcome;
        }
        const std::string_view status_line(buf.data() + pos, line->end - pos);
        const auto first_space = status_line.find(' ');
        const auto second_space = first_space == std::string_view::npos
                                      ? std::string_view::npos
                                      : status_line.find(' ', first_space + 1);
        if (first_space == std::string_view::npos || second_space == std::string_view::npos) {
            close();
            outcome.error = ErrorKind::MalformedResponse;
            co_return outcome;
        }
        const auto code =
            parse_size(status_line.substr(first_space + 1, second_space - first_space - 1));
        if (!code) {
            close();
            outcome.error = ErrorKind::MalformedResponse;
            co_return outcome;
        }
        outcome.status = static_cast<int>(*code);
        pos = line->next;
    }

    // ---- headers ----
    std::optional<std::size_t> content_length;
    bool chunked = false;
    bool conn_close = false;
    std::string content_encoding;
    while (true) {
        const auto header = co_await read_line();
        if (!header) {
            co_return outcome;
        }
        if (header->end == pos) {
            pos = header->next;
            break;
        }
        const std::string_view line(buf.data() + pos, header->end - pos);
        const auto colon = line.find(':');
        if (colon != std::string_view::npos) {
            const std::string name = ascii_lower(trim(line.substr(0, colon)));
            const std::string_view value = trim(line.substr(colon + 1));
            if (name == "content-length") {
                content_length = parse_size(value);
            } else if (name == "transfer-encoding" && ci_contains(value, "chunked")) {
                chunked = true;
            } else if (name == "retry-after" && (outcome.status == 429 || outcome.status == 503)) {
                outcome.retry_after = parse_retry_after(value, std::chrono::system_clock::now());
            } else if (name == "connection" && ci_contains(value, "close")) {
                conn_close = true;
            } else if (name == "content-encoding") {
                content_encoding = ascii_lower(value);
            }
        }
        pos = header->next;
    }

    if (outcome.status >= 400) {
        outcome.error = ErrorKind::HttpError;
        outcome.keep_alive = false;
        close();
        co_return outcome;
    }
    if (!content_encoding.empty() && content_encoding != "identity") {
        outcome.error = ErrorKind::UnsupportedEncoding;
        outcome.keep_alive = false;
        close();
        co_return outcome;
    }

    const auto compact = [&] {
        // An unsigned constant, 32 KiB.
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        if (pos > buf.size() / 2 && pos > (1U << 15)) {
            buf.erase(0, pos);
            pos = 0;
        }
    };

    if (chunked) {
        // Waits until `n` bytes from `pos` are buffered; false if the connection failed.
        auto need = [&](std::size_t n) -> asio::awaitable<bool> {
            while (buf.size() - pos < n) {
                const auto err = co_await fill_more();
                if (err) {
                    close();
                    outcome.error = *err;
                    co_return false;
                }
            }
            co_return true;
        };
        while (true) {
            const auto size_line = co_await read_line();
            if (!size_line) {
                co_return outcome;
            }
            const auto chunk_size =
                parse_hex_size(std::string_view(buf.data() + pos, size_line->end - pos));
            if (!chunk_size) {
                close();
                outcome.error = ErrorKind::MalformedResponse;
                co_return outcome;
            }
            pos = size_line->next;
            if (*chunk_size == 0) {
                // Trailer headers (usually none) up to the terminating blank line.
                while (true) {
                    const auto trailer = co_await read_line();
                    if (!trailer) {
                        co_return outcome;
                    }
                    const bool blank = trailer->end == pos;
                    pos = trailer->next;
                    if (blank) {
                        break;
                    }
                }
                break;
            }
            // The data, then CRLF or a bare LF.
            if (!co_await need(*chunk_size + 1)) {
                co_return outcome;
            }
            deliver(std::string_view(buf).substr(pos, *chunk_size));
            pos += *chunk_size;
            if (buf[pos] == '\r') {
                if (!co_await need(2)) {
                    co_return outcome;
                }
                ++pos;
            }
            if (buf[pos] != '\n') {
                close();
                outcome.error = ErrorKind::MalformedResponse;
                co_return outcome;
            }
            ++pos;
            compact();
        }
    } else if (content_length) {
        std::size_t remaining = *content_length;
        while (remaining > 0) {
            if (pos >= buf.size()) {
                const auto err = co_await fill_more();
                if (err) {
                    close();
                    outcome.error = *err;
                    co_return outcome;
                }
                continue;
            }
            const std::size_t take = std::min(buf.size() - pos, remaining);
            deliver(std::string_view(buf).substr(pos, take));
            pos += take;
            remaining -= take;
            compact();
        }
    } else {
        conn_close = true;
        if (pos < buf.size()) {
            deliver(std::string_view(buf).substr(pos));
            pos = buf.size();
        }
        while (true) {
            const auto err = co_await fill_more();
            if (err == ErrorKind::RequestTimeout || err == ErrorKind::TtftTimeout) {
                close();
                outcome.error = *err;
                co_return outcome;
            }
            if (err) {
                break;  // EOF marks the end of the body
            }
            deliver(std::string_view(buf).substr(pos));
            // All delivered: keep none of it, or the whole body would build up in `buf`.
            buf.clear();
            pos = 0;
        }
    }

    outcome.ok = true;
    outcome.keep_alive = !conn_close;
    if (!outcome.keep_alive) {
        close();
    }
    co_return outcome;
}

}  // namespace tokstress::net
