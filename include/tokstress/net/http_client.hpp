#pragma once

#include <asio.hpp>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "tokstress/error.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/time.hpp"

namespace tokstress::net {

struct HttpOutcome {
    bool ok = false;
    int status = 0;
    ErrorKind error = ErrorKind::None;  ///< `NoResponse` iff no response byte was read
                                        ///< (timeouts excepted)
    bool request_sent = false;  ///< a write was started; false if a deadline had already passed
    std::optional<TimePoint> first_byte_at;  ///< timestamped the instant any byte is read
    std::optional<Duration> retry_after;     ///< `Retry-After` of a 429 or 503
    bool keep_alive = true;                  ///< false if the server asked to close the socket
    /// A 3xx's `Location`, made safe to print: credentials masked, control characters replaced,
    /// at most `kMaxLocationChars`. Empty for any other status, or a 3xx without one.
    std::string location;
};

/// The most of a redirect's `Location` that is kept, "..." included.
inline constexpr std::size_t kMaxLocationChars = 200;

/// Called once per raw body chunk (post chunked-decoding), in socket-read-sized pieces - not
/// per token. SSE assembly, JSON parsing and per-token timestamping all happen in the caller;
/// `HttpClient` only knows about bytes.
/// Returns true once the wait for the first token is over; until then `SendDeadlines::first_token`
/// applies.
using BodySink = std::function<bool(std::string_view)>;

/// Absolute limits for one `send()`. Each stops applying once its milestone is reached.
struct SendDeadlines {
    TimePoint first_byte;   ///< first response byte, else `FirstByteTimeout`
    TimePoint first_token;  ///< first time `BodySink` returns true, else `TtftTimeout`
    TimePoint request;      ///< complete response, else `RequestTimeout`
};

/// Extension point: how to talk to the server at the transport level. `Http1Client` is the only
/// implementation today; a future `Http2Client` (multiplexed streams per connection) plugs in
/// behind this same interface with no change to `ConnectionPool` or `Worker`.
class HttpClient {
public:
    HttpClient() = default;
    virtual ~HttpClient() = default;

    /// Connects (and TLS-handshakes) if not already connected. Returns the failure reason, or
    /// nullopt on success / already-connected.
    virtual asio::awaitable<std::optional<ErrorKind>> ensure_connected(
        Duration connect_timeout) = 0;

    /// Writes `request`, reads the status line and headers, then streams the decoded body to
    /// `on_body` until the response ends. Leaves the connection open for reuse unless the server
    /// asked to close it (`HttpOutcome::keep_alive == false`) or an error occurred.
    ///
    /// The earliest applicable deadline names the error; ties go to the first one in
    /// `SendDeadlines`. If one has already passed on entry, nothing is written and the connection
    /// stays open. Every byte read from the socket is appended to `raw_capture` unless it is null
    /// (`--dump-stream`): status line, headers and body before any decoding.
    virtual asio::awaitable<HttpOutcome> send(const HttpRequest& request, const BodySink& on_body,
                                              const SendDeadlines& deadlines,
                                              std::string* raw_capture) = 0;

    [[nodiscard]] virtual bool is_open() const = 0;
    virtual void close() = 0;

protected:
    // Not through the interface (that would slice), only by a derived class (C.67).
    HttpClient(const HttpClient&) = default;
    HttpClient& operator=(const HttpClient&) = default;
    HttpClient(HttpClient&&) = default;
    HttpClient& operator=(HttpClient&&) = default;
};

}  // namespace tokstress::net
