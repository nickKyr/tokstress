#pragma once

#include <string_view>

namespace tokstress {

/// Classification of why a request did not produce a usable stream. Every non-success path in
/// the engine maps to one of these instead of throwing, so a run never crashes on a server or
/// network problem - it counts it (constraint: "errors are classified and counted, not crashes").
enum class ErrorKind {
    None,                   ///< request succeeded
    ConnectRefused,         ///< connect refused (ECONNREFUSED): nothing listens on the port
    ConnectReset,           ///< connect reset (ECONNRESET): the accept queue is full (macOS)
    ConnectFailed,          ///< any other connect failure: DNS, unreachable, TLS handshake
    ConnectTimeout,         ///< connect did not complete within --connect-timeout
    ConnectionWaitTimeout,  ///< never sent: deadline passed while queueing or connecting
    FirstByteTimeout,       ///< no response byte within --first-byte-timeout
    TtftTimeout,            ///< no first content token within --ttft-timeout
    RequestTimeout,         ///< request did not complete within --request-timeout
    HttpError,              ///< HTTP status >= 400 on the initial response
    NoResponse,             ///< connection closed before any response byte arrived
    MidStreamDisconnect,    ///< connection closed mid-response, after at least one byte
    IncompleteStream,       ///< tokens, then a clean end without [DONE], finish_reason or usage
    EmptyResponse,          ///< a complete 200 response without a single content token
    UnsupportedEncoding,    ///< a compressed (`Content-Encoding`) response; we ask for identity
    MalformedResponse,      ///< SSE/JSON the adapter could not parse
    MissingUsage,           ///< strict --tokens-from=usage and the server omitted `usage`
    Cancelled,              ///< run stopped (drain deadline) while the request was in flight
};

[[nodiscard]] constexpr std::string_view to_string(ErrorKind kind) noexcept {
    switch (kind) {
        case ErrorKind::None:
            return "none";
        case ErrorKind::ConnectRefused:
            return "connect_refused";
        case ErrorKind::ConnectReset:
            return "connect_reset";
        case ErrorKind::ConnectFailed:
            return "connect_failed";
        case ErrorKind::ConnectTimeout:
            return "connect_timeout";
        case ErrorKind::ConnectionWaitTimeout:
            return "connection_wait_timeout";
        case ErrorKind::FirstByteTimeout:
            return "first_byte_timeout";
        case ErrorKind::TtftTimeout:
            return "ttft_timeout";
        case ErrorKind::RequestTimeout:
            return "request_timeout";
        case ErrorKind::HttpError:
            return "http_error";
        case ErrorKind::NoResponse:
            return "no_response";
        case ErrorKind::MidStreamDisconnect:
            return "mid_stream_disconnect";
        case ErrorKind::IncompleteStream:
            return "incomplete_stream";
        case ErrorKind::EmptyResponse:
            return "empty_response";
        case ErrorKind::UnsupportedEncoding:
            return "unsupported_encoding";
        case ErrorKind::MalformedResponse:
            return "malformed_response";
        case ErrorKind::MissingUsage:
            return "missing_usage";
        case ErrorKind::Cancelled:
            return "cancelled";
    }
    return "unknown";
}

/// The client gave up because a time limit passed.
[[nodiscard]] constexpr bool is_timeout(ErrorKind kind) noexcept {
    return kind == ErrorKind::ConnectTimeout || kind == ErrorKind::ConnectionWaitTimeout ||
           kind == ErrorKind::FirstByteTimeout || kind == ErrorKind::TtftTimeout ||
           kind == ErrorKind::RequestTimeout;
}

/// No connection could be established.
[[nodiscard]] constexpr bool is_connect_error(ErrorKind kind) noexcept {
    return kind == ErrorKind::ConnectRefused || kind == ErrorKind::ConnectReset ||
           kind == ErrorKind::ConnectFailed || kind == ErrorKind::ConnectTimeout;
}

}  // namespace tokstress
